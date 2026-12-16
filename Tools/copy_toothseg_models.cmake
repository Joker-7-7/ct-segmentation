set(semantic "Dataset121_ToothFairy2_Teeth/nnUNetTrainer_onlyMirror01_DASegOrd0__nnUNetPlans__3d_fullres_resample_torch_256_bs8_ctnorm/fold_5/checkpoint_final.pth")
set(instance "Dataset123_ToothFairy2fixed_teeth_spacing02_brd3px/nnUNetTrainer__nnUNetPlans__3d_fullres_resample_torch_192_bs8_ctnorm/fold_5/checkpoint_final.pth")

if(NOT EXISTS "${TOOTHSEG_MODEL_SOURCE}/${semantic}" OR
   NOT EXISTS "${TOOTHSEG_MODEL_SOURCE}/${instance}")
    message(STATUS "ToothSeg checkpoints are missing from ${TOOTHSEG_MODEL_SOURCE}; skipping model deployment")
    return()
endif()

message(STATUS "Deploying ToothSeg checkpoints from ${TOOTHSEG_MODEL_SOURCE} to ${TOOTHSEG_MODEL_DESTINATION}")

if(CMAKE_VERSION VERSION_LESS "3.26")
    set(copy_command copy_directory)
else()
    set(copy_command copy_directory_if_different)
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E ${copy_command}
        "${TOOTHSEG_MODEL_SOURCE}" "${TOOTHSEG_MODEL_DESTINATION}"
    RESULT_VARIABLE result)
if(NOT result EQUAL 0 OR
   NOT EXISTS "${TOOTHSEG_MODEL_DESTINATION}/${semantic}" OR
   NOT EXISTS "${TOOTHSEG_MODEL_DESTINATION}/${instance}")
    message(FATAL_ERROR "Failed to copy ToothSeg checkpoints from ${TOOTHSEG_MODEL_SOURCE}")
endif()
