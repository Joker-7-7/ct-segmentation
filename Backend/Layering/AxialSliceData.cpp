#include "AxialSliceData.hpp"

using namespace Dicom::Viewer::Slicer;

AxialSliceData::AxialSliceData() :
    AbstractSliceData(ProjectionType::Axial)
{
}

void AxialSliceData::SetupCamera() noexcept
{
}
