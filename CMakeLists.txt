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
endif()

# OpenRenderGraph and ORGModuleServices: the host's targets, or the source trees ORG_OPENRENDERGRAPH_DIR and ORG_MODULE_SERVICES_DIR
# name (the same two variables for every ORG module).
if(NOT TARGET ORGModuleServices::ORGModuleServices)
    set(ORG_MODULE_SERVICES_DIR "" CACHE PATH "ORGModuleServices source tree")
    if(NOT EXISTS "${ORG_MODULE_SERVICES_DIR}/cmake/OrgModule.cmake")
        message(FATAL_ERROR "ORGCORTAO needs ORGModuleServices, and there is no target ORGModuleServices::ORGModuleServices. Either add "
            "OpenRenderGraph and ORGModuleServices to the build before ORGCORTAO, or set ORG_MODULE_SERVICES_DIR to its source tree "
            "(https://github.com/panthuncia/ORGModuleServices); it is \"${ORG_MODULE_SERVICES_DIR}\".")
    endif()
    set(ORG_MODULE_SERVICES_CMAKE_DIR "${ORG_MODULE_SERVICES_DIR}/cmake")
endif()
include("${ORG_MODULE_SERVICES_CMAKE_DIR}/OrgModule.cmake")
org_module_dependencies(ORGCORTAO)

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
org_module_shader_files(Cortao "" ${CORTAO_SHADER_FILES})
org_module_shader_files(Cortao "CORTAO" ${CORTAO_REFERENCE_SHADER_FILES})

# cortao_stage_module_shaders(<target> <stage dir>): stages the shaders into <stage dir> before <target> builds.
function(cortao_stage_module_shaders target stage_dir)
    org_module_stage_shaders(Cortao "${target}" "${stage_dir}")
endfunction()

# The boundary: nothing here includes a host's or another module's headers, or names a host resource.
org_module_switch(ORGCORTAO_BUILD_TESTS "Build ORGCORTAO's tests")
if(ORGCORTAO_BUILD_TESTS)
    org_module_boundary_audit(CortaoModuleBoundaryAudit INCLUDE_PREFIX ORGCORTAO/ SHADER_PREFIXES CortaoShaders/ ORGModuleServices/)
endif()
