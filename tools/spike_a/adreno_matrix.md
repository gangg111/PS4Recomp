### Adreno 740-850 Vulkan feature matrix

Source: public reports in the Vulkan hardware database, fetched 2026-12-15 from
`https://vulkan.gpuinfo.org/api/v3/getprofile.php?id=<report id>`. Column header `GPU/id` gives
the Adreno model and the last three digits of the report id (full ids below). 1 = supported,
0 = not supported, - = not in the report. Only the Fold7 (Adreno 830, driver 512.800.64) was
measured on hardware (`probe_fold7.txt`).

#### Newest two reports per GPU

Report ids: 740: 54065, 53962; 750: 54051, 53989; 830: 54194, 54145; 840: 54209, 54148;
850: 54173, 54129.

```
feature                                740/065  740/962  750/051  750/989  830/194  830/145  840/209  840/148  850/173  850/129
textureCompressionBC                         1        1        1        1        1        1        1        1        1        1
BC7 sampled                                  1        1        1        1        1        1        1        1        1        1
BC6H sampled                                 1        1        1        1        1        1        1        1        1        1
geometryShader                               1        1        1        1        1        1        1        1        1        1
tessellationShader                           1        1        1        1        1        1        1        1        1        1
shaderFloat64                                0        1        0        1        0        0        0        0        0        0
shaderInt64                                  0        1        1        1        1        1        1        1        1        1
shaderBufferInt64Atomics                     0        1        1        1        1        1        1        1        0        1
shaderSharedInt64Atomics                     0        0        0        0        0        0        1        1        0        1
dualSrcBlend                                 1        1        1        1        1        1        1        1        1        1
logicOp                                      1        1        1        1        1        1        1        1        1        1
wideLines                                    1        1        1        1        1        1        1        1        1        1
depthClamp                                   1        1        1        1        1        1        1        1        1        1
fillModeNonSolid                             1        1        1        1        1        1        1        1        1        1
descriptorBindingPartiallyBound              1        1        1        1        1        1        1        1        1        1
bufferDeviceAddress                          1        1        1        1        1        1        1        1        1        1
timelineSemaphore                            1        1        1        1        1        1        1        1        1        1
shaderStorageImageReadWithoutFormat          1        1        1        1        1        1        1        1        1        1
D24_UNORM_S8 depth                           1        1        1        1        1        1        1        1        1        1
D32_SFLOAT_S8 depth                          1        1        1        1        1        1        1        1        1        1
ext external_memory_host                     0        0        0        0        0        1        1        1        0        1
ext external_memory_fd                       1        1        1        1        1        1        1        1        1        1
ext provoking_vertex                         1        1        1        1        1        1        1        1        1        1
ext extended_dynamic_state3                  0        0        0        0        0        0        0        0        0        0
ext graphics_pipeline_library                0        1        0        1        0        1        1        1        0        1
ext robustness2                              1        1        1        1        1        1        1        1        1        1
ext custom_border_color                      1        1        1        1        1        1        1        1        1        1
ext vertex_input_dynamic_state               1        1        1        1        1        1        1        1        1        1
ext depth_clip_control                       1        1        1        1        1        1        1        1        1        1
ext transform_feedback                       1        1        1        1        1        1        1        1        1        1
ext shader_stencil_export                    1        1        1        1        1        1        1        1        1        1
ext dynamic_rendering                        1        1        1        1        1        1        1        1        1        1
ext push_descriptor                          1        1        1        1        1        1        1        1        1        1
ext shader_atomic_int64                      0        1        1        1        1        1        1        1        0        1
maxPushConstantsSize                       256      256      256      256      256      256      256      256      256      256
maxBoundDescriptorSets                       7        7        7        7        7        7        7        7        7       31
maxComputeSharedMemorySize               32768    32768    32768    32768    32768    32768    32768    32768    32768    32768
```

#### Features that vary, one report per driver branch

Driver branches (report id: driver): 740: 54065 512.676.1, 49929 512.762.10, 52941 512.805.1,
53463 512.819.2, 53557 512.837.9, 52971 512.849.0, 53962 512.863.1; 750: 54051 512.762.49,
49592 512.819.2, 53989 512.840.0, 48137 512.849.0, 53935 512.863.1; 830: 54194 512.800.82,
53813 512.842.56, 53806 512.863.1, 53360 512.870.0, 54145 512.891.17.

```
gpu id     driver             shaderInt64  shaderFloat64 shaderBufferIn shaderSharedIn external_memor graphics_pipel extended_dynam
740 54065 0              0              0              0              0              0              0
740 49929 1              0              1              0              0              0              0
740 52941 1              0              1              0              0              0              0
740 53463 1              0              1              0              0              0              0
740 53557 1              0              1              0              0              0              0
740 52971 1              0              1              0              0              1              0
740 53962 1              1              1              0              0              1              0
750 54051 1              0              1              0              0              0              0
750 49592 1              0              1              0              0              0              0
750 53989 1              1              1              0              0              1              0
750 48137 1              0              1              0              0              0              0
750 53935 1              1              1              0              0              1              0
830 54194 1              0              1              0              0              0              0
830 53813 1              1              1              0              0              1              0
830 53806 1              1              1              0              0              1              0
830 53360 1              0              1              0              1              1              0
830 54145 1              0              1              0              1              1              0
```
