# ORGCORTAO

[CORTAO](https://github.com/theagentd/CORTAO) screen-space ambient occlusion for OpenRenderGraph hosts. It produces a
world-space bent normal and the visibility from the host's linear depth and normals.

`ORGCORTAO::CORTAO` has one entry point, `cortao::AddPasses(graph, options)` (`include/ORGCORTAO/Cortao.h`). It registers three
resources (`cortao::res`) and builds three compute passes into the graph, in order:

1. **Prepass:** packs linear depth and the normal into one `R32_UINT` per pixel, up to 8 mips. It also uploads the frame's constants.
2. **Main pass:** traces the occlusion rays, with 4 to 32 samples per pixel (`cortao::kSampleCounts`).
3. **Filter:** a depth- and normal-aware blur into `Cortao::OutputAO` (`R8G8B8A8_SNORM`: rgb the bent normal, a the visibility).

The host gives the passes, through `cortao::Options`:

- a module host, whose `IModulePipelineService` the passes declare their pipelines through;
- the render size and the sample count, both fixed for the graph. A frame of another size is skipped, with one error in the log:
  rebuild the graph when the render size changes;
- the names of its linear depth and normal resources;
- each frame's view (`cortao::Frame`): its matrices, near plane, size and frame number, and whether an upscaler accumulates frames;
- optionally, the tuning (`cortao::Parameters`), read once a frame.

CORTAO has no temporal filter. While an upscaler accumulates, the noise changes every frame. Without one, the noise is fixed and
the filter uses its larger kernel.

## Shaders

The host compiles the shaders at run time. `cortao_stage_module_shaders(<target> <dir>)` stages them into `<dir>`, which the module
registers as its shader root, the `CortaoShaders/` include prefix (`cortao::kShaderPrefix`), when the host passes `<dir>` as
`Options::shaderDirectory`:

- the entry shaders go at the root;
- the vendored CORTAO pass headers go in `CORTAO/`.

The shaders include the module ABI, `ORGModuleServices/Modules/orgModuleAbi.hlsli`, and nothing of the host's.

`CortaoModuleBoundaryAudit` (ctest) fails if a file here includes a host's header or names a host resource.

## Building

Build it as a subdirectory of a host that already has `OpenRenderGraph::OpenRenderGraph` and
`ORGModuleServices::ORGModuleServices`, or on its own:

```powershell
cmake -S . -B build -DORG_MODULE_SERVICES_DIR=<ORGModuleServices> -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
```

OpenRenderGraph, BasicRHI, BasicTelemetry and tree-sitter-hlsl are looked for beside ORGModuleServices. When they are elsewhere, name them with
`ORG_OPENRENDERGRAPH_DIR`, `ORG_BASICRHI_DIR`, `ORG_BASIC_TELEMETRY_DIR` and `ORG_MODULE_SERVICES_TREE_SITTER_HLSL_DIR`. These variables are the same
for every ORG module, and work in a host's build too. All of them are at `https://github.com/panthuncia/<name>`. Their packages, as vcpkg names them: spdlog,
flecs, boost-container-hash, directxmath, directx-headers, vulkan-headers (also with the Vulkan backend off), tracy, tbb and tree-sitter.

`ORGCORTAO_BUILD_TESTS` builds the tests: on by default on its own, off in a host.

## License

`third_party/CORTAO` is the CORTAO reference implementation v1.0.3, MIT-licensed, by Daniel Isheden (see its `LICENSE`).
