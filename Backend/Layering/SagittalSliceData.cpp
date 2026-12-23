#include "SagittalSliceData.hpp"

#include <vtkCamera.h>

using namespace Dicom::Viewer::Slicer;

SagittalSliceData::SagittalSliceData() :
    AbstractSliceData(ProjectionType::Sagittal)
{
}

void SagittalSliceData::SetupCamera() noexcept
{
    renderer_->GetActiveCamera()->Azimuth(180.0);
}
