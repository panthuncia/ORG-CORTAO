# ORGCORTAO: CORTAO screen-space ambient occlusion for OpenRenderGraph hosts. This directory is the root of the ORG-CORTAO
# repository: it builds as a subdirectory of a host (BasicRenderer adds it) or on its own.
#
# Target ORGCORTAO::CORTAO: cortao::AddPasses (ORGCORTAO/Cortao.h) registers the module's resources and builds its three passes
# into a graph. Its C++ includes OpenRenderGraph, ORGModuleServices, its own headers and the vendored CORTAO reference
# (third_party/CORTAO); its shaders include each other and the module ABI (ORGModuleServices/). What it asks of the host comes
# through cortao::Options: a module host (pipelines), the names of the host's linear depth and normals, and each frame's view.
cmake_minimum_required(VERSION 3.21)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(ORGCORTAO LANGUAGES C CXX)
    enable_testing()
    # Standalone, OpenRenderGraph and ORGModuleServices come from source trees.
    set(ORGCORTAO_OPENRENDERGRAPH_DIR "${CMAKE_CURRENT_LIST_DIR}/external/OpenRenderGraph" CACHE PATH "OpenRenderGraph source tree")
    set(ORGCORTAO_MODULE_SERVICES_DIR "${CMAKE_CURRENT_LIST_DIR}/external/ORGModuleServices" CACHE PATH "ORGModuleServices source tree")
    if(NOT TARGET OpenRenderGraph::OpenRenderGraph)
        add_subdirectory("${ORGCORTAO_OPENRENDERGRAPH_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/OpenRenderGraph")
    endif()
    if(NOT TARGET ORGModuleServices::ORGModuleServices)
        add_subdirectory("${ORGCORTAO_MODULE_SERVICES_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/_deps/ORGModuleServices")
    endif()
endif()

add_library(ORGCORTAO STATIC
    include/ORGCORTAO/Cortao.h
    src/Cortao.cpp
    src/CortaoFrameCheck.h
    src/CortaoLookupTables.cpp
    src/CortaoLookupTables.h
    third_party/CORTAO/CORTAOBentNormalLookupTable16Rays.h
    third_party/CORTAO/CORTAOOccluderLookupTable16Rays.h
    third_party/CORTAO/CORTAOParameters.h)
add_library(ORGCORTAO::CORTAO ALIAS ORGCORTAO)
set_target_properties(ORGCORTAO PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(ORGCORTAO
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/third_party/CORTAO")
target_link_libraries(ORGCORTAO PUBLIC OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(ORGCORTAO PRIVATE /Zc:preprocessor /EHsc)
endif()

# The shaders. A host compiles them at run time from the folder cortao_stage_module_shaders stages them into, registered as
# the "CortaoShaders/" include prefix:
#   <dir>/          the three entry shaders (pipelines name them CortaoShaders/<file>) and cortaoCommon.hlsli
#   <dir>/CORTAO/   the vendored CORTAO pass headers (third_party/CORTAO)
set(CORTAO_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/CORTAOFilter.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/CORTAOMain.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/CORTAOPrepass.hlsl"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/cortaoCommon.hlsli")
set(CORTAO_REFERENCE_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/third_party/CORTAO/CORTAOBase.h"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/CORTAO/CORTAOFilterPass.h"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/CORTAO/CORTAOMainPass.h"
    "${CMAKE_CURRENT_LIST_DIR}/third_party/CORTAO/CORTAOPrepass.h")
target_sources(ORGCORTAO PRIVATE ${CORTAO_SHADER_FILES} ${CORTAO_REFERENCE_SHADER_FILES})
set_source_files_properties(${CORTAO_SHADER_FILES} ${CORTAO_REFERENCE_SHADER_FILES} PROPERTIES HEADER_FILE_ONLY ON)
# Global properties, because hosts call cortao_stage_module_shaders from their own directories.
set_property(GLOBAL PROPERTY CORTAO_SHADER_FILES ${CORTAO_SHADER_FILES})
set_property(GLOBAL PROPERTY CORTAO_REFERENCE_SHADER_FILES ${CORTAO_REFERENCE_SHADER_FILES})

# cortao_stage_module_shaders(<target> <stage dir>): stages the shaders into <stage dir> before <target> builds.
function(cortao_stage_module_shaders target stage_dir)
    get_property(CORTAO_SHADER_FILES GLOBAL PROPERTY CORTAO_SHADER_FILES)
    get_property(CORTAO_REFERENCE_SHADER_FILES GLOBAL PROPERTY CORTAO_REFERENCE_SHADER_FILES)
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_CortaoShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/CORTAO"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${CORTAO_SHADER_FILES} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${CORTAO_REFERENCE_SHADER_FILES} "${stage_dir}/CORTAO"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${CORTAO_SHADER_FILES} ${CORTAO_REFERENCE_SHADER_FILES}
        COMMENT "Staging the CORTAO module's shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_CortaoShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_CortaoShaders)
endfunction()

# The boundary: nothing here includes a host's headers or names a host resource.
add_test(NAME CortaoModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}" "-DCORTAO_MODULE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}" -P "${CMAKE_CURRENT_LIST_DIR}/cmake/CortaoModuleBoundaryAudit.cmake")
