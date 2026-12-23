#include "CoronalSliceData.hpp"

using namespace Dicom::Viewer::Slicer;

CoronalSliceData::CoronalSliceData() :
    AbstractSliceData(ProjectionType::Coronal)
{
}

void CoronalSliceData::SetupCamera() noexcept
{
}
