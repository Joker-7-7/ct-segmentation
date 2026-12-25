cmake_minimum_required(VERSION 3.20)

project(Segmentation VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/resources/temp)

find_package(Qt6 REQUIRED COMPONENTS
    Core
    Quick
    Network
)

find_package(Boost 1.85.0 REQUIRED)
find_package(VTK REQUIRED COMPONENTS
    CommonComputationalGeometry GUISupportQt InteractionImage InteractionStyle
    InteractionWidgets IOImage IOGeometry IOPLY ImagingColor ImagingSources ImagingStencil ImagingGeneral
    RenderingAnnotation RenderingFreeType RenderingImage RenderingOpenGL2
    RenderingVolumeOpenGL2
)
set(SEGMENTATION_VTK_LIBRARIES ${VTK_LIBRARIES})
# vtk-dicom can be built inside VTK (Windows SDK) or installed separately.
if(NOT TARGET VTK::DICOM)
    find_package(DICOM CONFIG REQUIRED)
endif()
find_package(ITK REQUIRED COMPONENTS
    ITKVtkGlue ITKIOGDCM ITKIONIFTI ITKAnisotropicSmoothing ITKConnectedComponents
    ITKDistanceMap ITKImageGradient ITKImageGrid ITKImageIntensity ITKImageStatistics
    ITKThresholding ITKWatersheds
)
if(APPLE)
    # Homebrew ITK exports its build SDK's C headers. Let AppleClang search
    # the active SDK after the libc++ wrappers, even if the SDK paths differ.
    list(FILTER ITK_INCLUDE_DIRS EXCLUDE REGEX "/MacOSX[^/]*[.]sdk/usr/include/?$")
endif()
include(${ITK_USE_FILE})

set(Sources "")
set(Headers "")

file(GLOB_RECURSE backend_headers CONFIGURE_DEPENDS Backend/*.h*)
list(APPEND Headers ${backend_headers})

file(GLOB_RECURSE backend_sources CONFIGURE_DEPENDS Backend/*.cpp)
list(APPEND Sources ${backend_sources})

file(GLOB_RECURSE ui_headers UI/*.h*)
list(APPEND Headers ${ui_headers})

file(GLOB_RECURSE ui_sources UI/*.cpp)
list(APPEND Sources ${ui_sources})

file (GLOB         QtResources *.qrc)
if(NOT APPLE)
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/Gui/Assets" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}")
endif()

add_executable(${PROJECT_NAME} WIN32 MACOSX_BUNDLE ${Sources} ${QtResources} ${Headers})
if(APPLE)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.github.joker-7-7.ct-segmentation"
        MACOSX_BUNDLE_BUNDLE_NAME "CT Segmentation"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    )
    set(SEGMENTATION_RESOURCES "$<TARGET_BUNDLE_CONTENT_DIR:${PROJECT_NAME}>/Resources")
else()
    set(SEGMENTATION_RESOURCES "$<TARGET_FILE_DIR:${PROJECT_NAME}>")
endif()

set(TOOTHSEG_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/toothseg-source" CACHE PATH "Local ToothSeg source tree")
set(TOOTHSEG_MODEL_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/toothseg-model/nnUNet_results" CACHE PATH "Extracted ToothSeg checkpoints")
if(EXISTS "${TOOTHSEG_SOURCE_DIR}/toothseg/datasets/toothfairy2/fdi_pair_distrs.json")
    set(TOOTHSEG_DEPLOY_DIR "${SEGMENTATION_RESOURCES}/toothseg-source")
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${TOOTHSEG_SOURCE_DIR}/toothseg" "${TOOTHSEG_DEPLOY_DIR}/toothseg"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${TOOTHSEG_SOURCE_DIR}/pyproject.toml"
            "${TOOTHSEG_SOURCE_DIR}/setup.py"
            "${TOOTHSEG_SOURCE_DIR}/LICENSE"
            "${TOOTHSEG_DEPLOY_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${TOOTHSEG_SOURCE_DIR}/README.md"
            "${TOOTHSEG_DEPLOY_DIR}/readme.md"
        VERBATIM)
else()
    message(WARNING "ToothSeg source not found at ${TOOTHSEG_SOURCE_DIR}; individual-tooth inference will be unavailable")
endif()

set(ENDOPLANNER_DEPLOY_DIRECTORY "${SEGMENTATION_RESOURCES}/endoplanner")
set(TOOTHSEG_MODEL_DEPLOY_DIRECTORY "${SEGMENTATION_RESOURCES}/toothseg-model/nnUNet_results")
set(TOOTHSEG_SCRIPT_DEPLOY_DIRECTORY "${SEGMENTATION_RESOURCES}/toothseg-source/scripts")
add_custom_target(ToothSegModelFiles ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${TOOTHSEG_SCRIPT_DEPLOY_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/Tools/toothseg_bootstrap.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tools/toothseg_worker.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tools/toothseg_inference.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tools/pulp_inference.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/Tools/EndoPlanner-LICENSE"
        "${TOOTHSEG_SCRIPT_DEPLOY_DIRECTORY}"
    COMMAND ${CMAKE_COMMAND}
        "-DTOOTHSEG_MODEL_SOURCE=${TOOTHSEG_MODEL_DIRECTORY}"
        "-DTOOTHSEG_MODEL_DESTINATION=${TOOTHSEG_MODEL_DEPLOY_DIRECTORY}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/Tools/copy_toothseg_models.cmake"
    COMMENT "Copying ToothSeg checkpoints next to Segmentation when available"
    VERBATIM)
add_dependencies(${PROJECT_NAME} ToothSegModelFiles)

set(ENDOPLANNER_MODEL_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/endoplanner" CACHE PATH "EndoPlanner checkpoint directory")
set(ENDOPLANNER_CHECKPOINT "${ENDOPLANNER_MODEL_DIRECTORY}/STU-NET-S-HM-CLS-V2_2026.pth")
if(EXISTS "${ENDOPLANNER_CHECKPOINT}")
    add_custom_target(EndoPlannerModelFiles ALL
        COMMAND ${CMAKE_COMMAND} -E make_directory "${ENDOPLANNER_DEPLOY_DIRECTORY}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ENDOPLANNER_CHECKPOINT}" "${ENDOPLANNER_DEPLOY_DIRECTORY}"
        COMMENT "Copying EndoPlanner checkpoint next to Segmentation"
        VERBATIM)
    add_dependencies(${PROJECT_NAME} EndoPlannerModelFiles)
endif()

target_include_directories(${PROJECT_NAME} PUBLIC ${Boost_INCLUDE_DIR})

target_link_libraries(${PROJECT_NAME}
                                PRIVATE Qt6::Core Qt6::Quick Qt6::Network
                                PRIVATE VTK::DICOM ${SEGMENTATION_VTK_LIBRARIES}
                                PRIVATE ${ITK_LIBRARIES}
)

vtk_module_autoinit(
    TARGETS ${PROJECT_NAME}
    MODULES ${SEGMENTATION_VTK_LIBRARIES}
)

option(SEGMENTATION_BUILD_TESTS "Build label-system regression tests" OFF)
if(SEGMENTATION_BUILD_TESTS)
    enable_testing()
    target_compile_definitions(${PROJECT_NAME} PRIVATE SEGMENTATION_BUILD_TESTS)
    add_executable(SegmentationLabelsTest
        Tests/LabelsTest.cpp
        Backend/Overlay/PaintbrushInteractorStyle.cpp
        Backend/Overlay/BrushCursorController.cpp
        Backend/Overlay/BrushPaintContext.cpp
        Backend/Overlay/PaintbrushSettings.cpp
        Backend/Overlay/BrushWatershedPipeline.cpp
        Backend/GraphicPrimitives/Vector3D.cpp
        UI/Adapters/LabelListModel.cpp
        UI/Adapters/LabelListModel.hpp
        Backend/Segmentation/LabelMetaData.cpp
        Backend/Segmentation/ManualSegmentationManager.cpp
        Backend/Segmentation/SegmentationHistory.cpp
        Backend/Segmentation/SegmentationMask.cpp
        Backend/Segmentation/LabelMetadataStore.cpp
        Backend/Segmentation/LabelRegistry.cpp
        Backend/Segmentation/LabelMeshBuilder.cpp)
    target_include_directories(SegmentationLabelsTest PRIVATE ${Boost_INCLUDE_DIR})
    target_link_libraries(SegmentationLabelsTest PRIVATE Qt6::Core Qt6::Gui ${SEGMENTATION_VTK_LIBRARIES} ${ITK_LIBRARIES})
    vtk_module_autoinit(TARGETS SegmentationLabelsTest MODULES ${SEGMENTATION_VTK_LIBRARIES})
    add_test(NAME segmentation-labels COMMAND SegmentationLabelsTest)
    add_executable(ToothSegImportTest
        Tests/ToothSegImportTest.cpp
        UI/Adapters/DentalInferenceJob.cpp UI/Adapters/DentalInferenceJob.hpp
        Backend/Segmentation/InferenceMaskReader.cpp
        Backend/Segmentation/MergeToothSeg.cpp
        Backend/Segmentation/PulpSegmentation.cpp
        Backend/Segmentation/LabelMetaData.cpp)
    target_link_libraries(ToothSegImportTest PRIVATE Qt6::Core Qt6::Gui ${ITK_LIBRARIES} ${SEGMENTATION_VTK_LIBRARIES})
    target_include_directories(ToothSegImportTest PRIVATE ${Boost_INCLUDE_DIR})
    add_test(NAME toothseg-import COMMAND ToothSegImportTest)
    add_executable(DicomGeometryTest
        Tests/DicomGeometryTest.cpp
        Backend/SceneVtkData.cpp
        Backend/DicomRenderModule/SceneInteractionParameters/LayersConfiguration.cpp
        Backend/DicomRenderModule/SceneInteractionParameters/Representation.cpp
        Backend/ThirdParty/String.cpp
        Backend/Segmentation/InferenceMaskReader.cpp
        Backend/Segmentation/LabelMetaData.cpp
        Backend/Segmentation/SegmentationMask.cpp
        Backend/Segmentation/LabelMeshBuilder.cpp)
    target_link_libraries(DicomGeometryTest PRIVATE Qt6::Core Qt6::Quick VTK::DICOM
        ${SEGMENTATION_VTK_LIBRARIES} ${ITK_LIBRARIES})
    vtk_module_autoinit(TARGETS DicomGeometryTest MODULES ${SEGMENTATION_VTK_LIBRARIES})
    add_test(NAME dicom-geometry COMMAND DicomGeometryTest)
    add_executable(SegmentationProjectTest
        Tests/SegmentationProjectTest.cpp
        Backend/Segmentation/SegmentationProjectIO.cpp
        Backend/Segmentation/InferenceMaskReader.cpp
        Backend/Segmentation/LabelMetaData.cpp
        Backend/Segmentation/SegmentationMask.cpp)
    target_link_libraries(SegmentationProjectTest PRIVATE Qt6::Core Qt6::Gui
        ${ITK_LIBRARIES} ${SEGMENTATION_VTK_LIBRARIES})
    add_test(NAME segmentation-project COMMAND SegmentationProjectTest)
    add_executable(SegmentationExportTest
        Tests/SegmentationExportTest.cpp
        Backend/Segmentation/SegmentationExport.cpp
        Backend/Segmentation/SegmentationProjectIO.cpp
        Backend/Segmentation/InferenceMaskReader.cpp
        Backend/Segmentation/LabelMetaData.cpp
        Backend/Segmentation/SegmentationMask.cpp
        Backend/Segmentation/LabelMeshBuilder.cpp)
    target_link_libraries(SegmentationExportTest PRIVATE Qt6::Core Qt6::Gui
        ${ITK_LIBRARIES} ${SEGMENTATION_VTK_LIBRARIES})
    vtk_module_autoinit(TARGETS SegmentationExportTest MODULES ${SEGMENTATION_VTK_LIBRARIES})
    add_test(NAME segmentation-export COMMAND SegmentationExportTest)
endif()

if(APPLE)
    set(DENTAL_ORT_DEFAULT "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/dental-model/onnxruntime-osx-${CMAKE_SYSTEM_PROCESSOR}-1.20.1")
elseif(WIN32)
    set(DENTAL_ORT_DEFAULT "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/dental-model/onnxruntime-win-x64-1.20.1")
endif()
set(DENTAL_ORT_GPU "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/dental-model/onnxruntime-win-x64-gpu-1.20.1")
if(WIN32 AND EXISTS "${DENTAL_ORT_GPU}/lib/onnxruntime_providers_cuda.dll"
         AND EXISTS "${DENTAL_ORT_GPU}/lib/onnxruntime_providers_shared.dll")
    set(DENTAL_ORT_DEFAULT "${DENTAL_ORT_GPU}")
endif()
set(ONNXRUNTIME_ROOT "${DENTAL_ORT_DEFAULT}" CACHE PATH "Extracted ONNX Runtime C++ distribution (GPU package required for CUDA)")
set(DENTAL_INFERENCE_DEFAULT OFF)
if(ONNXRUNTIME_ROOT AND EXISTS "${ONNXRUNTIME_ROOT}/include/onnxruntime_cxx_api.h")
    set(DENTAL_INFERENCE_DEFAULT ON)
endif()
option(SEGMENTATION_BUILD_DENTAL_INFERENCE "Build native DentalSegmentator inference" ${DENTAL_INFERENCE_DEFAULT})
if(SEGMENTATION_BUILD_DENTAL_INFERENCE)
    # Keep headers and import library in sync with the DLLs when switching CPU/GPU packages.
    if(WIN32 AND NOT "${ONNXRUNTIME_ROOT}" STREQUAL "${DENTAL_PREVIOUS_ORT_ROOT}")
        unset(ONNXRUNTIME_INCLUDE_DIR CACHE)
        unset(ONNXRUNTIME_LIBRARY CACHE)
        set(DENTAL_PREVIOUS_ORT_ROOT "${ONNXRUNTIME_ROOT}" CACHE INTERNAL "Last ONNX Runtime package")
    endif()
    find_path(ONNXRUNTIME_INCLUDE_DIR onnxruntime_cxx_api.h HINTS "${ONNXRUNTIME_ROOT}/include" REQUIRED)
    find_library(ONNXRUNTIME_LIBRARY onnxruntime HINTS "${ONNXRUNTIME_ROOT}/lib" REQUIRED)
    add_executable(DentalInference Inference/Main.cpp Inference/Volume.cpp)
    add_dependencies(${PROJECT_NAME} DentalInference)
    if(APPLE)
        add_custom_target(DentalWorkerBundle
            COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:DentalInference>" "$<TARGET_FILE_DIR:${PROJECT_NAME}>"
            VERBATIM)
        add_dependencies(${PROJECT_NAME} DentalWorkerBundle)
    endif()
    set(DENTAL_MODEL_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/dental-model/exported" CACHE PATH "Exported dental ONNX model directory")
    set(DENTAL_MODEL_SOURCE_DIRECTORY "${DENTAL_MODEL_DIRECTORY}")
    if(NOT DENTAL_MODEL_SOURCE_DIRECTORY)
        set(DENTAL_MODEL_SOURCE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/dental-model/exported")
    endif()
    if(EXISTS "${DENTAL_MODEL_SOURCE_DIRECTORY}/dental.onnx")
        add_custom_target(DentalModelFiles ALL
            COMMAND ${CMAKE_COMMAND} -E make_directory "${SEGMENTATION_RESOURCES}/dental-model"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${DENTAL_MODEL_SOURCE_DIRECTORY}/dental.onnx"
                "${DENTAL_MODEL_SOURCE_DIRECTORY}/plans.json"
                "${DENTAL_MODEL_SOURCE_DIRECTORY}/dataset.json"
                "${DENTAL_MODEL_SOURCE_DIRECTORY}/gaussian.bin"
                "${SEGMENTATION_RESOURCES}/dental-model"
            COMMENT "Copying dental model next to Segmentation"
            VERBATIM)
        add_dependencies(${PROJECT_NAME} DentalModelFiles)
    else()
        message(WARNING "Dental model not found at ${DENTAL_MODEL_SOURCE_DIRECTORY}; segmentation will require the model in the application directory")
    endif()
    target_include_directories(DentalInference PRIVATE "${ONNXRUNTIME_INCLUDE_DIR}")
    target_link_libraries(DentalInference PRIVATE Qt6::Core ${ITK_LIBRARIES} "${ONNXRUNTIME_LIBRARY}")
    if(WIN32)
        add_custom_target(DentalOnnxRuntime ALL
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ONNXRUNTIME_ROOT}/lib/onnxruntime.dll" "$<TARGET_FILE_DIR:DentalInference>"
            VERBATIM)
        add_dependencies(${PROJECT_NAME} DentalOnnxRuntime)
        if(EXISTS "${ONNXRUNTIME_ROOT}/lib/onnxruntime_providers_cuda.dll")
            add_custom_target(DentalCudaProvider ALL
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ONNXRUNTIME_ROOT}/lib/onnxruntime_providers_shared.dll" "$<TARGET_FILE_DIR:DentalInference>"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ONNXRUNTIME_ROOT}/lib/onnxruntime_providers_cuda.dll" "$<TARGET_FILE_DIR:DentalInference>"
                VERBATIM)
            add_dependencies(${PROJECT_NAME} DentalCudaProvider)
            set(DENTAL_CUDA_RUNTIME_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/LocalAssets/dental-cuda-runtime" CACHE PATH "CUDA and cuDNN runtime DLLs for the dental inference worker")
            set(DENTAL_CUDA_DLLS
                "${DENTAL_CUDA_RUNTIME_ROOT}/nvidia/cuda_runtime/bin/cudart64_12.dll"
                "${DENTAL_CUDA_RUNTIME_ROOT}/nvidia/cublas/bin/cublas64_12.dll"
                "${DENTAL_CUDA_RUNTIME_ROOT}/nvidia/cublas/bin/cublasLt64_12.dll"
                "${DENTAL_CUDA_RUNTIME_ROOT}/nvidia/cufft/bin/cufft64_11.dll")
            file(GLOB DENTAL_CUDNN_DLLS "${DENTAL_CUDA_RUNTIME_ROOT}/nvidia/cudnn/bin/cudnn*.dll")
            list(APPEND DENTAL_CUDA_DLLS ${DENTAL_CUDNN_DLLS})
            if(EXISTS "${DENTAL_CUDA_RUNTIME_ROOT}/nvidia/cudnn/bin/cudnn64_9.dll")
                add_custom_target(DentalCudaRuntime
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${DENTAL_CUDA_DLLS} "$<TARGET_FILE_DIR:DentalInference>"
                    COMMENT "Copying CUDA and cuDNN runtime DLLs")
                add_dependencies(DentalCudaRuntime DentalInference)
                add_dependencies(${PROJECT_NAME} DentalCudaRuntime)
            else()
                message(WARNING "CUDA runtime not found at ${DENTAL_CUDA_RUNTIME_ROOT}; CUDA inference will not start without these DLLs")
            endif()
        endif()
    endif()
endif()
if(SEGMENTATION_BUILD_TESTS)
    add_executable(DentalResampleProbe Tests/DentalResampleProbe.cpp Inference/Volume.cpp)
endif()
if(SEGMENTATION_BUILD_TESTS AND SEGMENTATION_BUILD_DENTAL_INFERENCE)
    add_executable(DentalJobTest Tests/DentalJobTest.cpp
        UI/Adapters/DentalInferenceJob.cpp UI/Adapters/DentalInferenceJob.hpp
        Backend/Segmentation/InferenceMaskReader.cpp
        Backend/Segmentation/MergeToothSeg.cpp
        Backend/Segmentation/LabelMetaData.cpp)
    target_link_libraries(DentalJobTest PRIVATE Qt6::Core Qt6::Gui ${ITK_LIBRARIES} ${SEGMENTATION_VTK_LIBRARIES})
    target_include_directories(DentalJobTest PRIVATE ${Boost_INCLUDE_DIR})
    add_dependencies(DentalJobTest DentalInference)
endif()
