#include "UI/Adapters/LabelListModel.hpp"
#include "Backend/Segmentation/ManualSegmentationManager.hpp"
#include "Backend/Segmentation/LabelMeshBuilder.hpp"
#include "Backend/Overlay/BrushWatershedPipeline.h"
#include "Backend/Overlay/PaintbrushInteractorStyle.hpp"
#include <QCoreApplication>
#include <vtkActorCollection.h>
#include <vtkCamera.h>
#include <vtkImageData.h>
#include <vtkNew.h>
#include <vtkPointData.h>
#include <vtkPolyDataMapper.h>
#include <vtkPolyDataConnectivityFilter.h>
#include <vtkProperty.h>
#include <vtkRenderWindow.h>
#include <vtkShaderProperty.h>
#include <vtkUniforms.h>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>

void check(bool value, const char* message)
{
    if (value == false)
    {
        throw std::runtime_error(message);
    }
}

void CheckPaintSpans()
{
    using Mask = SegmentationMask::RLE3Type;
    SegmentationMask storage;
    storage.mask = Mask::New();
    storage.mask->SetRegions(Mask::RegionType({ { 5, 6, 7 } }, { { 8, 1, 1 } }));
    storage.mask->Allocate(true);
    auto& line = storage.mask->GetBuffer()->GetPixel({ { 6, 7 } });
    const Mask::RLLine runs{ { 2, 0 }, { 3, 1 }, { 1, 2 }, { 2, 0 } };
    const std::array<unsigned short, 8> original{ 0, 0, 1, 1, 1, 2, 0, 0 };

    // Compare every clipped, empty and in-bounds span against a dense row.
    for (int first = 4; first <= 13; ++first)
    {
        for (int last = 4; last <= 13; ++last)
        {
            for (unsigned short value = 0; value <= 3; ++value)
            {
                line = runs;
                storage.dirtyLabels = { 9 };
                auto expected = original;
                std::set<unsigned short> dirty{ 9 };
                for (int x = 5; x <= 12; ++x)
                {
                    if (first <= x && x <= last && expected[x - 5] != value)
                    {
                        dirty.insert(expected[x - 5]);
                        dirty.insert(value);
                        expected[x - 5] = value;
                    }
                }
                dirty.erase(0);
                const bool changed = storage.PaintSegment(6, 7, first, last, value);
                check(changed == (expected != original), "incorrect span change flag");
                check(storage.dirtyLabels == dirty, "incorrect dirty labels");
                std::size_t offset = 0;
                int previous = -1;
                for (const auto& [count, label] : line)
                {
                    check(count && label != previous, "non-canonical painted row");
                    previous = label;
                    for (int i = 0; i < count; ++i)
                    {
                        check(offset < expected.size() && expected[offset] == label, "wrong voxel");
                        ++offset;
                    }
                }
                check(offset == expected.size(), "incomplete painted row");
            }
        }
    }
}

void CheckLabelCenter()
{
    using Mask = SegmentationMask::RLE3Type;
    SegmentationMask storage;
    check(!storage.FindLabelCenter(12), "Found a label without a mask");
    storage.mask = Mask::New();
    storage.mask->SetRegions(Mask::RegionType({ { 5, 6, 7 } }, { { 12, 4, 3 } }));
    storage.mask->Allocate(true);
    check(!storage.FindLabelCenter(12) && !storage.FindLabelCenter(0), "Focused an empty label");

    storage.PaintSegment(8, 9, 7, 11, 12);
    storage.PaintSegment(8, 9, 16, 16, 12);
    // Five voxels centered at X=9 and one at X=16 give a centroid at X=10 1/6.
    check(storage.FindLabelCenter(12) == Mask::IndexType{ { 10, 8, 9 } }, "Wrong run weights");
    storage.RemoveLabel(12);
    check(!storage.FindLabelCenter(12), "Focused a removed tooth");

    // The rounded centroid belongs to a different label between the two roots.
    storage.PaintSegment(6, 7, 6, 6, 12);
    storage.PaintSegment(6, 7, 11, 11, 12);
    storage.PaintSegment(7, 7, 9, 9, 12);
    storage.PaintSegment(6, 7, 9, 9, 6);
    check(storage.FindLabelCenter(12) == Mask::IndexType{ { 9, 7, 7 } }, "Focused a gap");
    const double spacing[] = { 1, 6, 1 };
    storage.mask->SetSpacing(spacing);
    check(storage.FindLabelCenter(12) == Mask::IndexType{ { 11, 6, 7 } }, "Ignored CT spacing");
}

void CheckWatershedWindows()
{
    using Projection = ManualSegmentationManager::ProjectionType;
    using Region = BrushWatershedPipeline::ImageType3D::RegionType;
    auto volume = vtkSmartPointer<vtkImageData>::New();
    volume->SetDimensions(40, 42, 44);
    volume->AllocateScalars(VTK_FLOAT, 1);
    auto* pixels = static_cast<float*>(volume->GetScalarPointer());
    for (int i = 0; i < 40 * 42 * 44; ++i)
    {
        pixels[i] = static_cast<float>(i % 40);
    }
    auto reader = SegmentationMask::VTK2ITKFilterType::New();
    reader->SetInput(volume);
    reader->Update();

    BrushWatershedPipeline pipeline;
    pipeline.SetReader(reader);
    const auto window = [&](Projection view, int x, int y, int slice, int width) {
        pipeline.projectionType = view;
        pipeline.PrecomputeWatersheds(x, y, slice, width);
        return pipeline.GetFilter()->GetOutput()->GetLargestPossibleRegion();
    };

    // Both even and odd window parameters use inclusive bounds around the center.
    const Region small({ { 14, 15, 16 } }, { { 11, 11, 11 } });
    check(window(Projection::Axial, 19, 20, 21, 10) == small, "even watershed window");
    check(window(Projection::Axial, 19, 20, 21, 11) == small, "odd watershed window");
    check(
        window(Projection::Coronal, 19, 21, 20, 37) == Region({ { 1, 2, 3 } }, { { 37, 37, 37 } }),
        "coronal watershed axes"
    );
    check(
        window(Projection::Sagittal, 41, 20, 0, 21) ==
            Region({ { 0, 31, 10 } }, { { 11, 11, 21 } }),
        "sagittal watershed clipping"
    );
}

bool HasHighlight(vtkActor* actor)
{
    int selected = 0;
    auto* uniforms = actor->GetShaderProperty()->GetFragmentCustomUniforms();
    check(uniforms->GetUniformi("labelSelected", selected), "Missing label selection uniform");
    return selected != 0;
}

void CheckToothSurface()
{
    SegmentationMask storage;
    storage.mask = SegmentationMask::RLE3Type::New();
    SegmentationMask::RLE3Type::RegionType region;
    region.SetSize({ { 28, 16, 18 } });
    storage.mask->SetRegions(region);
    storage.mask->Allocate(true);
    storage.mask->FillBuffer(0);
    constexpr unsigned short label = 11;
    // Two blocks of the same label with one empty column and a narrow cusp.
    for (int z = 2; z <= 12; ++z)
    {
        for (int y = 2; y <= 13; ++y)
        {
            storage.PaintSegment(y, z, 2, 12, label);
            storage.PaintSegment(y, z, 14, 24, label);
        }
    }
    for (int y = 6; y <= 8; ++y)
    {
        storage.PaintSegment(y, 13, 6, 8, label);
        storage.PaintSegment(y, 14, 6, 8, label);
    }
    const auto mesh = LabelMeshBuilder::Build(storage, { label }, { label })
                          .at(label)
                          .pieces.at(LabelMeshBuilder::Whole);
    auto components = vtkSmartPointer<vtkPolyDataConnectivityFilter>::New();
    components->SetInputData(mesh);
    components->SetExtractionModeToAllRegions();
    components->Update();
    check(components->GetNumberOfExtractedRegions() == 2, "Smoothing closed a one-voxel gap");
    check(mesh->GetBounds()[5] > 14.0, "Smoothing erased the tooth cusp");
}

void CheckLabelGroups()
{
    LabelListModel anatomy;
    anatomy.replace({ { 12, "Upper tooth class 1", QColor(0xFD0007), true, true, 1 },
                      { 15, "Upper Teeth", QColor(0x22FE07), true, true } });
    anatomy.rename(12, "Edited");
    anatomy.setVisible(12, false);
    check(
        anatomy.data(anatomy.index(0), LabelListModel::ToothClassRole).toInt() == 1 &&
            anatomy.data(anatomy.index(1), LabelListModel::IsToothRole).toBool() &&
            anatomy.data(anatomy.index(1), LabelListModel::ToothClassRole).toInt() == 0,
        "tooth classification changed after editing"
    );
    check(
        anatomy.activeItem().value("caption") == "Edited" &&
            !anatomy.activeItem().value("labelVisible").toBool(),
        "stale active label details"
    );
    int visibilityChanges = 0;
    QObject::connect(&anatomy, &LabelListModel::labelsChanged, [&visibilityChanges] {
        ++visibilityChanges;
    });
    anatomy.setGroupVisible({ 12, 15, 65000 }, false);
    anatomy.setGroupVisible({ 12, 15 }, false);
    check(
        visibilityChanges == 1 && !anatomy.items()[1].isVisible,
        "group visibility must issue one refresh per change"
    );
    anatomy.setGroupVisible({ 12, 15 }, true);
    check(
        visibilityChanges == 2 && anatomy.items()[0].isVisible && anatomy.items()[1].isVisible,
        "batch visibility did not restore the full group"
    );
    const auto both = anatomy.items();
    anatomy.remove(12);
    check(anatomy.activeItem().value("caption") == "Upper Teeth", "stale selection after removal");
    const auto remaining = anatomy.items();
    int resets = 0;
    int updates = 0;
    QObject::connect(&anatomy, &LabelListModel::modelReset, [&resets] {
        ++resets;
    });
    QObject::connect(&anatomy, &LabelListModel::dataChanged, [&updates] {
        ++updates;
    });
    anatomy.restoreEdit(both, 12);
    check(
        anatomy.activeLabel() == 12 && anatomy.items()[0].toothClass == 1,
        "Undo did not insert the tooth at the original row"
    );
    anatomy.setGroupVisible({ 12, 15 }, false);
    anatomy.restoreEdit(both, 12);
    check(
        updates == 2 && anatomy.items()[0].isVisible && anatomy.items()[1].isVisible,
        "Undo did not refresh the group once"
    );
    anatomy.restoreEdit(remaining, 15);
    check(
        !resets && anatomy.rowCount() == 1 && anatomy.activeLabel() == 15,
        "Label history reset the browser or lost the selection"
    );
    anatomy.add(QColor(0xFD0007));
    anatomy.rename(12, "Upper tooth class 1");
    check(
        !anatomy.data(anatomy.index(1), LabelListModel::IsToothRole).toBool() &&
            anatomy.data(anatomy.index(1), LabelListModel::ToothClassRole).toInt() == 0,
        "manual label inherited tooth identity"
    );
    anatomy.clear();
    check(anatomy.activeItem().isEmpty(), "stale active label after reset");
}

void CheckEditHistory(SegmentationMask::VTK2ITKFilterType::Pointer reader)
{
    ManualSegmentationManager manager;
    manager.CreateEmptyMask(reader);
    auto& history = manager.history;
    std::optional<LabelMetadataStore> published;
    const LabelMetaData red{ 12, "Red", QColor(0xFD0007) };
    const LabelMetaData green{ 15, "Green", QColor(0x22FE07) };
    manager.metadata = { { red, green }, green.label };
    manager.PaintSegment(2, 1, 1, 5, red.label);
    int strokes = 0;
    manager.maskChanged.connect([&strokes] {
        ++strokes;
    });
    const auto initial = history.GetState().id;

    history.BeginStroke();
    manager.PaintSegment(2, 1, -2, 2, green.label);
    manager.PaintSegment(2, 1, 2, 3, green.label);
    manager.PaintSegment(3, 2, 6, 12, green.label);
    history.EndStroke();
    const auto painted = history.GetState().id;
    manager.storage.dirtyLabels.clear();
    check(strokes == 1 && history.Undo(published) && !published, "Stroke did not undo once");
    check(
        history.GetState().id == initial && !history.GetState().canUndo &&
            manager.IsSegmentSet(1, 5, 2, 1, red.label) && manager.IsPixelSet(0, 2, 1, 0) &&
            manager.IsSegmentSet(0, 7, 3, 2, 0) &&
            manager.storage.dirtyLabels == std::set<unsigned short>{ red.label, green.label },
        "Undo lost an overwritten run, a slice or a dirty surface"
    );
    history.BeginStroke();
    manager.PaintSegment(2, 1, 1, 5, red.label);
    manager.PaintSegment(-1, 1, 0, 3, green.label);
    history.EndStroke();
    check(
        strokes == 1 && history.Redo(published) && history.GetState().id == painted &&
            manager.IsSegmentSet(0, 3, 2, 1, green.label) &&
            manager.IsSegmentSet(6, 7, 3, 2, green.label),
        "A no-op stroke consumed redo or a repeated write lost its final value"
    );
    history.BeginStroke();
    manager.PaintSegment(2, 1, 1, 2, 0);
    history.EndStroke();
    const auto erased = history.GetState().id;
    check(
        history.Undo(published) && manager.IsSegmentSet(0, 3, 2, 1, green.label) &&
            history.Redo(published) && manager.IsSegmentSet(1, 2, 2, 1, 0) &&
            history.Undo(published),
        "Eraser history is not reversible"
    );

    history.EditLabels({ red }, green.label);
    check(
        !history.GetState().canRedo && history.GetState().id != erased &&
            manager.IsSegmentSet(0, 3, 2, 1, 0) && manager.IsPixelSet(4, 2, 1, red.label) &&
            manager.metadata.activeLabel == red.label,
        "Deleting a label failed to branch or damaged another label"
    );
    history.EditLabels({ red, green }, 0);
    check(
        history.Undo(published) && published && published->labels.size() == 1 &&
            history.Undo(published) && published && published->activeLabel == green.label &&
            manager.IsSegmentSet(0, 3, 2, 1, green.label) &&
            manager.IsPixelSet(7, 3, 2, green.label),
        "Reusing a color prevented restoring the original label and voxels"
    );
    check(
        history.Redo(published) && history.Redo(published) &&
            manager.metadata.activeLabel == green.label && manager.IsPixelSet(0, 2, 1, 0),
        "Recreated label inherited old voxels"
    );
    auto labels = manager.metadata.labels;
    labels[0].name = "Renamed";
    history.EditLabels(labels, 0);
    labels[0].isVisible = labels[1].isVisible = false;
    history.EditLabels(labels, 0);
    check(
        history.Undo(published) && published && published->labels.at(0).name == "Renamed" &&
            published->labels.at(0).isVisible && published->labels.at(1).isVisible &&
            history.Undo(published) && published && published->labels.at(0).name == "Red",
        "Rename and group visibility were not separate atomic steps"
    );
    manager.CreateEmptyMask(reader);
    check(!history.Undo(published) && !history.Redo(published), "History survived a CT change");
}

void CheckHistoryBudget(SegmentationMask::VTK2ITKFilterType::Pointer reader)
{
    ManualSegmentationManager manager(4096);
    manager.CreateEmptyMask(reader);
    auto& history = manager.history;
    std::optional<LabelMetadataStore> published;
    for (int i = 0; i < 40; ++i)
    {
        history.BeginStroke();
        manager.PaintSegment(0, 0, 0, 7, i % 2 + 1);
        history.EndStroke();
    }
    int retained = 0;
    while (history.Undo(published))
    {
        check(manager.IsSegmentSet(0, 7, 0, 0, retained % 2 + 1), "Partial stroke eviction");
        ++retained;
    }
    check(retained > 0 && retained < 40 && history.Redo(published), "History budget ignored");
    const auto before = history.GetState().id;
    history.EditLabels({ { 12, QString(5000, 'x'), QColor(0xFD0007) } }, 0);
    check(
        history.GetState().id != before && !history.Undo(published) && !history.Redo(published) &&
            manager.metadata.labels.size() == 1,
        "An oversized edit left unsafe history or was dropped"
    );
    ManualSegmentationManager tiny(1);
    tiny.CreateEmptyMask(reader);
    const auto empty = tiny.history.GetState().id;
    tiny.history.BeginStroke();
    tiny.PaintSegment(0, 0, 0, 2, 1);
    tiny.PaintSegment(1, 0, 0, 2, 1);
    tiny.history.EndStroke();
    check(
        tiny.history.GetState().id != empty && !tiny.history.Undo(published) &&
            tiny.IsPixelSet(1, 0, 0, 1) && tiny.IsPixelSet(1, 1, 0, 1),
        "Running out of history space interrupted a stroke"
    );
}

void CheckPulpLayer(ManualSegmentationManager& manager)
{
    const auto saved = manager.metadata;
    constexpr unsigned short tooth = 12, pulp = 15;
    manager.metadata.labels = { { tooth, "Tooth", QColor(0xFD0007), true, true, 6 },
                                { pulp, "Canals", QColor(0x22FE07), true, false, 0, 6 } };
    manager.metadata.activeLabel = pulp;
    auto& layer = manager.pulpLayers[pulp];
    layer.mask = SegmentationMask::RLE3Type::New();
    layer.mask->CopyInformation(manager.storage.mask);
    layer.mask->SetRegions(SegmentationMask::RLE3Type::RegionType({ { 1, 2, 1 } }, { { 4, 3, 3 } })
    );
    layer.mask->Allocate(true);
    manager.history.BeginStroke();
    manager.PaintSegment(3, 1, 2, 2, pulp);
    manager.history.EndStroke();
    std::optional<LabelMetadataStore> published;
    manager.metadata.activeLabel = tooth;
    check(
        manager.history.Undo(published) && layer.IsPixelSet(2, 3, 1, 0) &&
            manager.IsPixelSet(2, 3, 1, tooth) && manager.history.Redo(published),
        "Undo targeted the current selection instead of the edited crop"
    );
    manager.metadata.activeLabel = pulp;
    check(
        manager.IsPixelSet(2, 3, 1, pulp) && manager.storage.IsPixelSet(2, 3, 1, tooth),
        "Pulp painting overwrote the tooth"
    );
    for (int normal = 0; normal < 3; ++normal)
    {
        const int ijk[3] = { 2, 3, 1 };
        auto rgba = vtkSmartPointer<vtkImageData>::New();
        rgba->SetDimensions(8, 8, 1);
        rgba->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
        std::fill_n(static_cast<unsigned char*>(rgba->GetScalarPointer()), 8 * 8 * 4, 100);
        auto style = vtkSmartPointer<Backend::Overlay::PaintbrushInteractorStyle>::New();
        style->SetManager(std::shared_ptr<ManualSegmentationManager>(&manager, [](auto*) {
        }));
        style->SetData(rgba);
        style->SetProjectionType(static_cast<ManualSegmentationManager::ProjectionType>(normal));
        style->SetSlice(ijk[normal]);
        const auto pixel = [&] {
            return static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[normal == 0 ? 1 : 0], ijk[normal == 2 ? 1 : 2], 0)
            );
        };
        check(pixel()[1] > pixel()[0], "Missing cropped pulp overlay");
        manager.metadata.labels[1].isVisible = false;
        style->RefreshLabels();
        check(pixel()[0] > pixel()[1], "Hidden pulp did not reveal the tooth");
        manager.metadata.labels[1].isVisible = true;
    }
    manager.scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
    manager.RenderMask();
    const auto parent = manager.scene.labelActors.at(tooth).at(LabelMeshBuilder::Whole);
    check(
        manager.scene.labelActors.count(pulp) && parent->GetProperty()->GetOpacity() < 1,
        "Pulp surface is absent or occluded"
    );
    const auto canals = manager.scene.labelActors.at(pulp).at(LabelMeshBuilder::Whole);
    check(HasHighlight(canals) && !HasHighlight(parent), "Wrong active pulp surface");
    manager.metadata.activeLabel = tooth;
    manager.UpdateLabelAppearance();
    check(
        HasHighlight(parent) && !HasHighlight(canals) && parent->GetProperty()->GetOpacity() < 1,
        "Selecting the tooth hid the canals or left them highlighted"
    );
    manager.metadata.activeLabel = 0;
    manager.UpdateLabelAppearance();
    check(!HasHighlight(parent) && !HasHighlight(canals), "Stale highlight after deselection");
    manager.metadata.labels[1].isVisible = false;
    manager.UpdateLabelAppearance();
    check(parent->GetProperty()->GetOpacity() == 1, "Tooth did not regain opacity");
    manager.history.EditLabels({ manager.metadata.labels.front() }, pulp);
    check(
        manager.pulpLayers.empty() && manager.storage.IsPixelSet(2, 3, 1, tooth),
        "Deleting pulp removed the tooth"
    );
    check(
        manager.history.Undo(published) && published && published->labels.at(1).pulpForTooth == 6 &&
            manager.pulpLayers.at(pulp).IsPixelSet(2, 3, 1, pulp),
        "Deleting a canal lost the crop or its tooth association"
    );
    manager.RenderMask();
    check(
        manager.scene.labelActors.count(pulp) &&
            manager.scene.labelActors.at(tooth).at(LabelMeshBuilder::Whole) == parent &&
            manager.history.Redo(published) && !manager.scene.labelActors.count(pulp),
        "Restoring the cropped surface rebuilt the tooth or left a stale actor"
    );
    manager.history.Reset();
    manager.ClearSurfaces();
    manager.metadata = saved;
}

void CheckSurfacePicking()
{
    constexpr unsigned short back = 12, front = 15;
    ManualSegmentationManager manager;
    manager.metadata = {
        { { back, "Back", QColor(0xFD0007) }, { front, "Front", QColor(0x22FE07) } }, back
    };
    auto& scene = manager.scene;
    scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
    vtkNew<vtkRenderWindow> window;
    window->SetSize(400, 200);
    window->AddRenderer(scene.sceneRenderer);
    auto& mask = manager.storage.mask;
    mask = SegmentationMask::RLE3Type::New();
    mask->SetRegions(SegmentationMask::RLE3Type::SizeType{ { 32, 32, 32 } });
    mask->Allocate(true);
    for (int y = 19; y <= 27; ++y)
    {
        for (int z = 4; z <= 9; ++z)
        {
            manager.PaintSegment(y, z, 8, 24, back);
            manager.PaintSegment(y, z + 12, 12, 20, front);
        }
    }
    manager.RenderMask();
    auto* camera = scene.sceneRenderer->GetActiveCamera();
    camera->ParallelProjectionOn();
    camera->SetFocalPoint(16, 16, 12);
    camera->SetPosition(16, 16, 50);
    camera->SetParallelScale(20);
    scene.sceneRenderer->ResetCameraClippingRange();

    // Both surfaces lie above the center, at about 30% from the top of the view.
    check(scene.PickLabel(0.5, 0.3) == front, "Did not pick the closest surface");
    check(!scene.PickLabel(0.5, 0.7), "Picked a surface on the background");
    manager.metadata.labels.back().isVisible = false;
    manager.UpdateLabelAppearance();
    check(scene.PickLabel(0.5, 0.3) == back, "Hidden surface blocked the visible label");
    vtkNew<vtkRenderer> overlay;
    overlay->SetLayer(1);
    overlay->SetViewport(0.4, 0.6, 0.6, 0.8);
    window->AddRenderer(overlay);
    check(!scene.PickLabel(0.5, 0.3), "Picked through the orientation widget");
    window->RemoveRenderer(overlay);
    scene.RemoveLabel(back);
    check(!scene.PickLabel(0.5, 0.3), "Picked a removed actor");
}

void CheckSurfacePieces()
{
    constexpr unsigned short label = 12;
    ManualSegmentationManager manager;
    manager.metadata = { { { label, "Bone", QColor(0xFD0007) } }, label };
    auto& scene = manager.scene;
    scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
    vtkNew<vtkRenderWindow> window;
    window->SetSize(400, 300);
    window->AddRenderer(scene.sceneRenderer);
    auto& mask = manager.storage.mask;
    mask = SegmentationMask::RLE3Type::New();
    mask->SetRegions(SegmentationMask::RLE3Type::RegionType({ { 5, 6, 7 } }, { { 176, 176, 176 } })
    );
    const double spacing[] = { 0.3, 0.4, 1.5 };
    mask->SetSpacing(spacing);
    const double origin[] = { 10.0, -20.0, 30.0 };
    mask->SetOrigin(origin);
    auto direction = mask->GetDirection();
    direction[0][0] = direction[1][1] = 0;
    direction[0][1] = -1;
    direction[1][0] = 1;
    mask->SetDirection(direction);
    mask->Allocate(true);
    for (int z = 12; z <= 168; ++z)
    {
        for (int y = 12; y <= 168; ++y)
        {
            manager.PaintSegment(y, z, 12, 168, label);
        }
    }
    manager.RenderMask();
    const auto original = scene.labelActors.at(label);
    check(original.size() > 8, "Large surface was not partitioned");
    check(scene.PickLabel(0.5, 0.5) == label, "Cannot pick a tiled surface");
    // On the flat -X face, CT index x=11.5 maps to physical y=-16.55.
    bool checkedFace = false;
    for (const auto& [tile, actor] : original)
    {
        auto* mesh = vtkPolyDataMapper::SafeDownCast(actor->GetMapper())->GetInput();
        for (vtkIdType i = 0; i < mesh->GetNumberOfPoints(); ++i)
        {
            const auto* point = mesh->GetPoint(i);
            if (point[0] < -15 && point[0] > -25 && point[2] > 110 && point[2] < 130 &&
                point[1] < 0)
            {
                check(
                    std::abs(point[1] + 16.55) < 0.01 &&
                        mesh->GetPointData()->GetNormals()->GetComponent(i, 1) < -0.99,
                    "Tiled mesh lost its physical origin, spacing, direction or outward normal"
                );
                checkedFace = true;
                break;
            }
        }
    }
    check(checkedFace, "Expected physical face not found");
    const auto compareFullBuild = [&] {
        const auto expected = LabelMeshBuilder::Build(manager.storage, { label }).at(label);
        const auto& current = scene.labelActors.at(label);
        check(expected.pieces.size() == current.size(), "Missing or stale surface piece");
        for (const auto& [tile, reference] : expected.pieces)
        {
            auto* mapper = vtkPolyDataMapper::SafeDownCast(current.at(tile)->GetMapper());
            auto* actual = mapper->GetInput();
            check(
                actual->GetNumberOfPoints() == reference->GetNumberOfPoints() &&
                    actual->GetNumberOfCells() == reference->GetNumberOfCells(),
                "Local and full contour topology differ"
            );
            auto* normals = actual->GetPointData()->GetNormals();
            auto* expectedNormals = reference->GetPointData()->GetNormals();
            for (vtkIdType i = 0; i < actual->GetNumberOfPoints(); ++i)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    check(
                        std::abs(actual->GetPoint(i)[axis] - reference->GetPoint(i)[axis]) < 0.0001,
                        "Local surface positions differ from a full rebuild"
                    );
                    check(
                        std::abs(
                            normals->GetComponent(i, axis) - expectedNormals->GetComponent(i, axis)
                        ) < 0.001,
                        "Local normals differ from a full rebuild"
                    );
                }
            }
        }
    };
    // The eraser crosses two tile seams. Undo and redo must invalidate the same neighbors.
    manager.history.BeginStroke();
    for (int z = 93; z <= 105; ++z)
    {
        for (int y = 92; y <= 104; ++y)
        {
            manager.PaintSegment(y, z, 5, 28, 0);
        }
    }
    manager.history.EndStroke();
    manager.RenderMask();
    const auto reused = std::count_if(original.begin(), original.end(), [&](const auto& piece) {
        return scene.labelActors.at(label).at(piece.first) == piece.second;
    });
    check(
        reused > 0 && static_cast<std::size_t>(reused) < original.size(),
        "The brush rebuilt all or none of the surface"
    );
    compareFullBuild();
    std::optional<LabelMetadataStore> published;
    check(manager.history.Undo(published), "Cannot undo regional surface edit");
    manager.RenderMask();
    compareFullBuild();
    check(manager.history.Redo(published), "Cannot redo regional surface edit");
    manager.RenderMask();
    compareFullBuild();
    check(scene.PickLabel(0.5, 0.5) == label, "Lost label after rebuilding surface pieces");
    manager.metadata.labels.front().isVisible = false;
    manager.UpdateLabelAppearance();
    for (const auto& [tile, actor] : scene.labelActors.at(label))
    {
        check(
            !actor->GetVisibility() && !HasHighlight(actor), "Hidden piece retained its highlight"
        );
    }
    manager.ClearSurfaces();
    check(scene.sceneRenderer->GetActors()->GetNumberOfItems() == 0, "Surface cleanup left actors");

    // A single voxel normally vanishes during smoothing. When the last larger component is
    // erased, the full-volume discrete fallback must still find the distant voxel.
    manager.history.Reset();
    mask->FillBuffer(0);
    manager.metadata.labels.front().isVisible = true;
    manager.PaintSegment(168, 168, 168, 168, label);
    for (int z = 12; z <= 20; ++z)
    {
        for (int y = 12; y <= 20; ++y)
        {
            manager.PaintSegment(y, z, 12, 20, label);
        }
    }
    manager.RenderMask();
    check(!scene.labelActors.at(label).count(LabelMeshBuilder::Whole), "Expected tiled surface");
    for (int z = 12; z <= 20; ++z)
    {
        for (int y = 12; y <= 20; ++y)
        {
            manager.PaintSegment(y, z, 12, 20, 0);
        }
    }
    manager.RenderMask();
    check(
        scene.labelActors.at(label).count(LabelMeshBuilder::Whole),
        "Erasing the last smooth region hid a remaining voxel"
    );
    manager.PaintSegment(168, 168, 168, 168, 0);
    manager.RenderMask();
    check(!scene.labelActors.count(label), "The last erased voxel left a stale actor");
}

// A repeatable Release workload with a large curved surface and a small edit near its edge.
// Optional offscreen rendering measures VTK upload and draw separately from mesh generation.
void BenchmarkBrush(bool render)
{
    using Clock = std::chrono::steady_clock;
    const auto milliseconds = [](Clock::time_point start) {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    };
    constexpr int width = 384;
    constexpr int depth = 288;
    constexpr unsigned short label = 12;
    ManualSegmentationManager manager;
    manager.metadata = { { { label, "Bone", QColor(0xFD0007) } }, label };
    manager.scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
    auto& mask = manager.storage.mask;
    mask = SegmentationMask::RLE3Type::New();
    mask->SetRegions(SegmentationMask::RLE3Type::SizeType{ { width, width, depth } });
    mask->Allocate(true);
    for (int z = 0; z < depth; ++z)
    {
        for (int y = 0; y < width; ++y)
        {
            const double dy = (y - 192) / 170.0;
            const double dz = (z - 144) / 130.0;
            const double r = 1.0 - dy * dy - dz * dz;
            if (r > 0)
            {
                const int dx = static_cast<int>(170 * std::sqrt(r));
                manager.PaintSegment(y, z, 192 - dx, 192 + dx, label);
                if (r > 0.15)
                {
                    const int inner = static_cast<int>(170 * std::sqrt(r - 0.15));
                    manager.PaintSegment(y, z, 192 - inner, 192 + inner, 0);
                }
            }
        }
    }
    using Style = Backend::Overlay::PaintbrushInteractorStyle;
    std::array<vtkSmartPointer<Style>, 3> views;
    for (int axis = 0; axis < 3; ++axis)
    {
        auto& view = views[axis];
        view = vtkSmartPointer<Style>::New();
        view->SetSegmentationManage(&manager);
        auto rgba = vtkSmartPointer<vtkImageData>::New();
        rgba->SetDimensions(width, axis == 2 ? width : depth, 1);
        rgba->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
        std::fill_n(
            static_cast<unsigned char*>(rgba->GetScalarPointer()),
            rgba->GetNumberOfPoints() * 4,
            100
        );
        view->SetData(rgba);
        view->SetProjectionType(static_cast<ManualSegmentationManager::ProjectionType>(axis));
        view->SetSlice(axis == 2 ? 144 : 192);
    }
    auto start = Clock::now();
    manager.RenderMask();
    std::cout << "initial_ms " << milliseconds(start) << std::endl;
    vtkSmartPointer<vtkRenderWindow> window;
    if (render)
    {
        window = vtkSmartPointer<vtkRenderWindow>::New();
        window->SetOffScreenRendering(true);
        window->SetSize(800, 600);
        window->AddRenderer(manager.scene.sceneRenderer);
        window->Render();
        window->WaitForCompletion();
    }
    for (int step = 0; step < 6; ++step)
    {
        start = Clock::now();
        manager.history.BeginStroke();
        for (int y = 176; y <= 208; ++y)
        {
            manager.PaintSegment(y, 144, 353, 371, step % 2 ? label : 0);
        }
        manager.history.EndStroke();
        const auto stroke = milliseconds(start);
        start = Clock::now();
        manager.RenderMask();
        const auto mesh = milliseconds(start);
        start = Clock::now();
        for (auto& view : views)
        {
            view->RefreshLabels();
        }
        const auto slices = milliseconds(start);
        std::cout << "stroke_ms " << stroke << " mesh_ms " << mesh << " slices_ms " << slices;
        if (window)
        {
            start = Clock::now();
            window->Render();
            window->WaitForCompletion();
            std::cout << " render_ms " << milliseconds(start);
        }
        std::cout << std::endl;
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try
    {
        if (app.arguments().contains("--benchmark-brush"))
        {
            BenchmarkBrush(app.arguments().contains("--render"));
            return 0;
        }
        CheckPaintSpans();
        CheckLabelCenter();
        CheckWatershedWindows();
        CheckToothSurface();
        CheckSurfacePicking();
        CheckSurfacePieces();
        CheckLabelGroups();
        LabelListModel model;
        check(model.add(QColor("#123456")) == 0, "non-palette color accepted");
        check(model.add(QColor()) == 0, "invalid color accepted");
        const auto red = model.add(QColor(0xFD0007));
        const auto green = model.add(QColor(0x22FE07));
        check(red == 12 && green == 15, "source palette identities changed");
        model.add(QColor(0xFD0007));
        check(model.rowCount() == 2 && model.activeLabel() == red, "duplicate color identity");
        model.rename(green, "  Green  ");
        check(
            model.data(model.index(1), LabelListModel::CaptionRole).toString() == "Green", "rename"
        );
        model.rename(green, "   ");
        check(
            model.data(model.index(1), LabelListModel::CaptionRole).toString() == "Green",
            "empty rename"
        );
        model.select(65000);
        check(model.activeLabel() == red, "invalid selection");

        ManualSegmentationManager manager;
        auto volume = vtkSmartPointer<vtkImageData>::New();
        volume->SetDimensions(8, 6, 4);
        volume->AllocateScalars(VTK_FLOAT, 1);
        std::fill_n(static_cast<float*>(volume->GetScalarPointer()), 8 * 6 * 4, 0.0f);
        auto reader = SegmentationMask::VTK2ITKFilterType::New();
        reader->SetInput(volume);
        reader->Update();
        CheckEditHistory(reader);
        CheckHistoryBudget(reader);
        manager.CreateEmptyMask(reader);
        manager.metadata.labels = model.items();
        manager.PaintSegment(-1, 0, 0, 2, red);
        manager.PaintSegment(0, 0, -5, 20, red);
        check(manager.IsSegmentSet(0, 7, 0, 0, red), "edge span clipping");
        manager.RemoveLabel(red);
        manager.metadata.activeLabel = red;
        check(manager.CanPaint(), "visible label not paintable");
        // All projections must rebuild from the original grayscale, without accumulating tint.
        manager.PaintSegment(3, 1, 2, 2, red);
        for (int normal = 0; normal < 3; ++normal)
        {
            const int dimensions[3] = { 8, 6, 4 };
            const int ijk[3] = { 2, 3, 1 };
            const int horizontal = normal == 0 ? 1 : 0;
            const int vertical = normal == 2 ? 1 : 2;
            auto rgba = vtkSmartPointer<vtkImageData>::New();
            rgba->SetDimensions(dimensions[horizontal], dimensions[vertical], 1);
            rgba->AllocateScalars(VTK_UNSIGNED_CHAR, 4);
            auto* begin = static_cast<unsigned char*>(rgba->GetScalarPointer());
            std::fill_n(begin, dimensions[horizontal] * dimensions[vertical] * 4, 100);
            auto style = vtkSmartPointer<Backend::Overlay::PaintbrushInteractorStyle>::New();
            style->SetManager(std::shared_ptr<ManualSegmentationManager>(&manager, [](auto*) {
            }));
            style->SetData(rgba);
            style->SetProjectionType(static_cast<ManualSegmentationManager::ProjectionType>(normal)
            );
            style->SetSlice(ijk[normal]);
            auto* pixel = static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[horizontal], ijk[vertical], 0)
            );
            const auto expected = (253 * 80 + 100 * 175) / 255;
            check(pixel[0] == expected, "wrong projection overlay");
            style->RefreshLabels();
            pixel = static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[horizontal], ijk[vertical], 0)
            );
            check(pixel[0] == expected, "overlay tint accumulated");
            manager.metadata.labels[0].isVisible = false;
            style->RefreshLabels();
            pixel = static_cast<unsigned char*>(
                rgba->GetScalarPointer(ijk[horizontal], ijk[vertical], 0)
            );
            check(pixel[0] == 100, "hidden overlay was not cleared");
            manager.metadata.labels[0].isVisible = true;
            style->SetSlice(dimensions[normal]); // One past end must not read an RLE line.
        }
        CheckPulpLayer(manager);
        manager.RemoveLabel(red);
        manager.PaintSegment(2, 1, 1, 5, red);
        check(manager.PaintSegment(2, 1, 3, 4, green), "new label span was not written");
        check(
            manager.PaintSegment(2, 1, 3, 4, green) == false,
            "unchanged span was reported as modified"
        );
        check(
            manager.storage.dirtyLabels.count(red) && manager.storage.dirtyLabels.count(green),
            "overwritten label was not marked dirty"
        );
        check(
            manager.IsPixelSet(1, 2, 1, red) && manager.IsPixelSet(3, 2, 1, green),
            "overlapping label ownership"
        );
        auto intervals = manager.FindIntervalsWithValue(0, 7, 2, 1, red);
        for (auto span : intervals)
        {
            manager.PaintSegment(2, 1, span.first, span.second, 0);
        }
        check(
            manager.IsPixelSet(3, 2, 1, green) && manager.IsPixelSet(1, 2, 1, 0),
            "erase touched another label"
        );
        manager.PaintSegment(2, 1, 0, 1, red);
        manager.RemoveLabel(red);
        check(
            manager.IsPixelSet(0, 2, 1, 0) && manager.IsPixelSet(3, 2, 1, green),
            "delete touched another label"
        );
        const auto& line = manager.storage.mask->GetBuffer()->GetPixel({ { 2, 1 } });
        int count = 0;
        unsigned short previous = 65535;
        for (auto run : line)
        {
            check(run.first && run.second != previous, "invalid RLE after delete");
            count += run.first;
            previous = run.second;
        }
        check(count == 8, "RLE line length changed");
        model.setVisible(red, false);
        manager.metadata.labels = model.items();
        check(
            manager.CanPaint() == false && manager.ColorFor(red).a == 0, "hidden label paintable"
        );
        check(manager.ColorFor(green).g == 254, "palette color mismatch");
        manager.scene.sceneRenderer = vtkSmartPointer<vtkRenderer>::New();
        manager.RenderMask();
        check(
            manager.scene.labelActors.count(green) == 1 &&
                manager.scene.labelActors.count(red) == 0,
            "per-label surfaces"
        );
        const auto actor = manager.scene.labelActors.at(green).at(LabelMeshBuilder::Whole);
        const auto mesh = vtkPolyDataMapper::SafeDownCast(actor->GetMapper())->GetInput();
        check(mesh && mesh->GetPointData()->GetNormals(), "label mesh has no smooth normals");
        check(
            actor->GetProperty()->GetInterpolation() == VTK_PHONG, "label actor is not Phong shaded"
        );
        check(manager.storage.dirtyLabels.empty(), "rendered labels remained dirty");
        manager.PaintSegment(4, 2, 5, 5, red);
        manager.RenderMask();
        check(
            manager.scene.labelActors.at(green).at(LabelMeshBuilder::Whole) == actor &&
                manager.scene.labelActors.count(red),
            "unchanged label surface was rebuilt"
        );
        const auto active = manager.scene.labelActors.at(red).at(LabelMeshBuilder::Whole);
        check(!active->GetVisibility() && !HasHighlight(active), "Hidden label highlighted");
        manager.metadata.labels[0].isVisible = true;
        manager.UpdateLabelAppearance();
        check(
            active->GetVisibility() && HasHighlight(active) && !HasHighlight(actor) &&
                manager.scene.labelActors.at(red).at(LabelMeshBuilder::Whole) == active &&
                manager.storage.dirtyLabels.empty(),
            "Showing the active label did not restore its highlight in place"
        );
        manager.metadata.labels[0].isTooth = true;
        manager.ClearToothSurfaces();
        check(
            manager.scene.labelActors.count(red) == 0 &&
                manager.scene.renderedLabels.count(red) == 0 &&
                manager.scene.labelActors.at(green).at(LabelMeshBuilder::Whole) == actor,
            "clearing teeth affected a preserved surface or retained the old tooth"
        );
        manager.RenderMask();
        check(
            manager.scene.labelActors.at(green).at(LabelMeshBuilder::Whole) == actor &&
                HasHighlight(manager.scene.labelActors.at(red).at(LabelMeshBuilder::Whole)),
            "Rebuilt tooth lost its highlight or changed another surface"
        );
        manager.PaintSegment(4, 2, 5, 5, 0);
        manager.RenderMask();
        check(
            manager.scene.labelActors.at(green).at(LabelMeshBuilder::Whole) == actor &&
                manager.scene.labelActors.count(red) == 0,
            "erased label surface was retained"
        );
        model.setVisible(green, false);
        manager.metadata.labels = model.items();
        manager.UpdateLabelAppearance();
        check(
            manager.scene.labelActors.at(green).at(LabelMeshBuilder::Whole)->GetVisibility() == 0,
            "3D visibility"
        );
        manager.CreateEmptyMask(reader);
        check(
            manager.IsPixelSet(3, 2, 1, 0) && manager.scene.labelActors.empty(),
            "reload retained mask/surfaces"
        );
        model.remove(red);
        check(model.activeLabel() == green && model.rowCount() == 1, "selection after delete");
        model.remove(green);
        check(model.activeLabel() == 0 && model.rowCount() == 0, "last label removal");
        std::cout
            << "Label model, palette, mask, erase, deletion, visibility and reload tests passed\n";
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
