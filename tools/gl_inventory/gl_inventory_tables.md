## A. Overview

- Calls: **996**
- Files with calls: **51**
- Distinct functions: **131**
- Categories: 9

## B. Category totals

| Category | Title | Calls | Share | Distinct fns | Top functions |
|---|---|---:|---:|---:|---|
| create | Create / Allocate | 74 | 7.4% | 8 | glGenBuffers 22, glGenTextures 17, glGenFramebuffers 11, glGenVertexArrays 11, glCreateShader 5, glCreateProgram 4 |
| upload | Upload / Transfer | 62 | 6.2% | 9 | glBufferData 26, glTexImage2D 14, glBufferSubData 7, glShaderSource 5, glGenerateMipmap 3, glRenderbufferStorage 3 |
| bind | Bind / Target | 240 | 24.1% | 11 | glBindBuffer 57, glBindFramebuffer 46, glBindVertexArray 39, glBindTexture 38, glFramebufferTexture2D 16, glActiveTexture 13 |
| draw | Draw / Dispatch | 11 | 1.1% | 7 | glDrawElements 5, glBlitFramebuffer 1, glDispatchCompute 1, glDrawArrays 1, glDrawArraysInstanced 1, glDrawElementsInstanced 1 |
| state | Pipeline State | 370 | 37.1% | 41 | glTexParameteri 68, glDisable 62, glEnable 31, glDepthMask 25, glViewport 22, glColorMask 16 |
| readback | Readback / Logs | 17 | 1.7% | 8 | glGetBufferSubData 4, glReadPixels 3, glGetProgramInfoLog 2, glGetQueryObjectiv 2, glGetQueryObjectui64v 2, glGetShaderInfoLog 2 |
| other | Query / Misc | 117 | 11.7% | 14 | glGetAttribLocation 38, glGetIntegerv 36, glGetUniformLocation 10, glCheckFramebufferStatus 4, glGetProgramiv 4, glGetShaderiv 4 |
| delete | Delete / Release | 57 | 5.7% | 8 | glDeleteBuffers 17, glDeleteShader 12, glDeleteTextures 8, glDeleteProgram 6, glDeleteFramebuffers 5, glDeleteQueries 4 |
| context | Context (GLFW/GLAD) | 48 | 4.8% | 25 | glfwWindowHint 7, glfwGetWindowUserPointer 5, glfwGetTime 4, glfwMakeContextCurrent 3, glfwTerminate 3, gladLoadGLLoader 2 |

Unclassified functions: **0**

## C. File x Category matrix

| File | Total | create | upload | bind | draw | state | readback | other | delete | context |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| renderer/vfx/VfxRenderer.cpp | 159 | 9 | 9 | 22 | 2 | 67 | 4 | 31 | 15 | . |
| framework/geometry.cpp | 104 | 17 | 10 | 30 | . | 2 | 1 | 37 | 7 | . |
| framework/texture.cpp | 88 | 10 | 12 | 22 | . | 42 | . | . | 1 | 1 |
| application/RuntimeVfxRenderVerification.cpp | 78 | 4 | 2 | 22 | 1 | 32 | 2 | 6 | 9 | . |
| framebuffer/framebuffer.cpp | 38 | 7 | . | 24 | . | 4 | . | 3 | . | . |
| renderer/EnvironmentRenderTargets.cpp | 38 | 4 | 6 | 17 | . | 9 | . | . | 2 | . |
| framework/shader.cpp | 35 | 5 | 3 | 2 | . | 17 | 2 | 3 | 3 | . |
| renderer/PBRGBufferRenderTargets.cpp | 34 | 3 | 2 | 12 | . | 9 | . | 1 | 7 | . |
| application/RuntimeSceneGeometrySourceVerification.cpp | 31 | 1 | . | 7 | . | 8 | 3 | 11 | 1 | . |
| application/Application.cpp | 24 | . | . | . | . | . | . | . | . | 24 |
| renderer/PBRDeferredClusteredLightGrid.cpp | 23 | 2 | 4 | 12 | 2 | . | 1 | . | 2 | . |
| renderer/PBRGBufferPass.cpp | 21 | . | . | 2 | . | 16 | . | 3 | . | . |
| renderer/RenderState.cpp | 21 | . | . | . | . | 21 | . | . | . | . |
| renderer/PostProcessPass.cpp | 17 | . | . | 5 | 2 | 10 | . | . | . | . |
| renderer/EnvironmentProfile.cpp | 16 | 2 | 2 | 4 | . | 8 | . | . | . | . |
| renderer/PBRShadowAtlasRenderPass.cpp | 16 | . | . | 4 | . | 10 | . | 2 | . | . |
| mesh/instancedMesh.h | 15 | 1 | 3 | 6 | . | 3 | . | 1 | 1 | . |
| renderer/PBRDeferredLightingPass.cpp | 15 | . | . | 4 | . | 11 | . | . | . | . |
| renderer/PerObjectUniformBuffer.cpp | 15 | 2 | 4 | 9 | . | . | . | . | . | . |
| renderer/PointShadowRenderPass.cpp | 15 | 1 | . | 3 | . | 8 | . | 2 | 1 | . |
| renderer/PBRGBufferDebugPass.cpp | 13 | . | . | 2 | . | 11 | . | . | . | . |
| renderer/PBRShadowAtlasRenderTargets.cpp | 13 | 2 | 1 | 2 | . | 5 | . | 1 | 2 | . |
| application/RuntimeRhiOwnerVerification.cpp | 12 | . | . | . | . | . | . | . | . | 12 |
| renderer/Bloom/Bloom.cpp | 12 | . | . | 6 | 2 | 4 | . | . | . | . |
| renderer/IBLDebugPass.cpp | 12 | . | . | 2 | . | 10 | . | . | . | . |
| renderer/DirectionalShadowRenderPass.cpp | 11 | . | . | 3 | . | 6 | . | 2 | . | . |
| renderer/FrameRenderState.cpp | 11 | . | . | 1 | . | 10 | . | . | . | . |
| renderer/IBLPrecomputePass.cpp | 11 | . | 1 | 3 | . | 5 | . | 2 | . | . |
| renderer/PBRDeferredClusteredLightDebugPass.cpp | 11 | . | . | . | . | 11 | . | . | . | . |
| renderer/PBRDeferredTiledLightDebugPass.cpp | 11 | . | . | . | . | 11 | . | . | . | . |
| renderer/PBRDeferredTiledLightGrid.cpp | 11 | 2 | 2 | 5 | . | . | . | . | 2 | . |
| renderer/RendererGpuTimerQueryPool.cpp | 9 | 1 | . | . | . | 4 | 2 | . | 2 | . |
| application/RuntimeNoOpRendererBackend.cpp | 7 | . | . | 1 | . | 6 | . | . | . | . |
| application/RuntimeVerificationCapture.cpp | 6 | . | . | 1 | . | 1 | 1 | 3 | . | . |
| application/RuntimeVfxPerfVerification.cpp | 6 | . | . | . | . | . | . | 6 | . | . |
| renderer/PBRDeferredLightBuffer.cpp | 6 | 1 | 1 | 3 | . | . | . | . | 1 | . |
| renderer/PBRDepthPrepass.cpp | 6 | . | . | . | . | 6 | . | . | . | . |
| application/RuntimeEditorLifecycle.cpp | 5 | . | . | . | . | . | . | . | . | 5 |
| renderer/MeshDraw.cpp | 4 | . | . | 2 | 2 | . | . | . | . | . |
| application/RuntimeGraphicsLifecycle.cpp | 2 | . | . | . | . | 1 | . | 1 | . | . |
| application/RuntimeSolarSystemVerification.cpp | 2 | . | . | . | . | . | 1 | 1 | . | . |
| renderer/PBRShadowResourceBinder.cpp | 2 | . | . | 2 | . | . | . | . | . | . |
| tools/legacyExperiments/LegacyExperimentRunner.cpp | 2 | . | . | . | . | . | . | . | . | 2 |
| application/RuntimeEditorPanelCoordinator.cpp | 1 | . | . | . | . | . | . | . | . | 1 |
| application/RuntimeGuiHost.cpp | 1 | . | . | . | . | . | . | . | . | 1 |
| application/RuntimeViewport.cpp | 1 | . | . | . | . | 1 | . | . | . | . |
| framebuffer/framebuffer.h | 1 | . | . | . | . | . | . | . | 1 | . |
| renderer/MaterialBinder.cpp | 1 | . | . | . | . | . | . | . | . | 1 |
| renderer/PBRObjectUniformBinder.cpp | 1 | . | . | . | . | . | . | . | . | 1 |
| renderer/renderer.cpp | 1 | . | . | . | . | 1 | . | . | . | . |
| wrapper/GL_ERROR_FIND.cpp | 1 | . | . | . | . | . | . | 1 | . | . |

## D. Top-20 call sites per category

Ordering: files by call count in the category (descending), then file path, then line.

### create (Create / Allocate) - 74 calls

1. `framework/geometry.cpp:122` `glGenBuffers`
2. `framework/geometry.cpp:260` `glGenVertexArrays`
3. `framework/geometry.cpp:269` `glGenBuffers`
4. `framework/geometry.cpp:543` `glGenVertexArrays`
5. `framework/geometry.cpp:556` `glGenBuffers`
6. `framework/geometry.cpp:813` `glGenVertexArrays`
7. `framework/geometry.cpp:825` `glGenBuffers`
8. `framework/geometry.cpp:941` `glGenVertexArrays`
9. `framework/geometry.cpp:949` `glGenBuffers`
10. `framework/geometry.cpp:1097` `glGenVertexArrays`
11. `framework/geometry.cpp:1110` `glGenBuffers`
12. `framework/geometry.cpp:1139` `glGenVertexArrays`
13. `framework/geometry.cpp:1149` `glGenBuffers`
14. `framework/geometry.cpp:1189` `glGenVertexArrays`
15. `framework/geometry.cpp:1196` `glGenBuffers`
16. `framework/geometry.cpp:1224` `glGenVertexArrays`
17. `framework/geometry.cpp:1236` `glGenBuffers`
18. `framework/texture.cpp:16` `glGenTextures`
19. `framework/texture.cpp:46` `glGenTextures`
20. `framework/texture.cpp:85` `glGenTextures`

_showing 20 of 74 sites; files represented here (category calls): framework/geometry.cpp (17), framework/texture.cpp (10), renderer/vfx/VfxRenderer.cpp (9), framebuffer/framebuffer.cpp (7), framework/shader.cpp (5), application/RuntimeVfxRenderVerification.cpp (4), renderer/EnvironmentRenderTargets.cpp (4), renderer/PBRGBufferRenderTargets.cpp (3), renderer/EnvironmentProfile.cpp (2), renderer/PBRDeferredClusteredLightGrid.cpp (2), renderer/PBRDeferredTiledLightGrid.cpp (2), renderer/PBRShadowAtlasRenderTargets.cpp (2), renderer/PerObjectUniformBuffer.cpp (2), application/RuntimeSceneGeometrySourceVerification.cpp (1), mesh/instancedMesh.h (1), renderer/PBRDeferredLightBuffer.cpp (1), renderer/PointShadowRenderPass.cpp (1), renderer/RendererGpuTimerQueryPool.cpp (1)_

### upload (Upload / Transfer) - 62 calls

1. `framework/texture.cpp:18` `glTexImage2D`
2. `framework/texture.cpp:48` `glTexImage2D`
3. `framework/texture.cpp:98` `glTexImage2D`
4. `framework/texture.cpp:132` `glTexSubImage2D`
5. `framework/texture.cpp:160` `glTexImage2D`
6. `framework/texture.cpp:250` `glTexImage2D`
7. `framework/texture.cpp:300` `glTexImage2D`
8. `framework/texture.cpp:302` `glGenerateMipmap`
9. `framework/texture.cpp:328` `glTexImage2D`
10. `framework/texture.cpp:441` `glTexImage3D`
11. `framework/texture.cpp:480` `glTexImage2D`
12. `framework/texture.cpp:510` `glTexImage2DMultisample`
13. `framework/geometry.cpp:124` `glBufferData`
14. `framework/geometry.cpp:271` `glBufferData`
15. `framework/geometry.cpp:558` `glBufferData`
16. `framework/geometry.cpp:827` `glBufferData`
17. `framework/geometry.cpp:951` `glBufferData`
18. `framework/geometry.cpp:1112` `glBufferData`
19. `framework/geometry.cpp:1151` `glBufferData`
20. `framework/geometry.cpp:1198` `glBufferData`

_showing 20 of 62 sites; files represented here (category calls): framework/texture.cpp (12), framework/geometry.cpp (10), renderer/vfx/VfxRenderer.cpp (9), renderer/EnvironmentRenderTargets.cpp (6), renderer/PBRDeferredClusteredLightGrid.cpp (4), renderer/PerObjectUniformBuffer.cpp (4), framework/shader.cpp (3), mesh/instancedMesh.h (3), application/RuntimeVfxRenderVerification.cpp (2), renderer/EnvironmentProfile.cpp (2), renderer/PBRDeferredTiledLightGrid.cpp (2), renderer/PBRGBufferRenderTargets.cpp (2), renderer/IBLPrecomputePass.cpp (1), renderer/PBRDeferredLightBuffer.cpp (1), renderer/PBRShadowAtlasRenderTargets.cpp (1)_

### bind (Bind / Target) - 240 calls

1. `framework/geometry.cpp:123` `glBindBuffer`
2. `framework/geometry.cpp:199` `glBindBuffer`
3. `framework/geometry.cpp:221` `glBindBuffer`
4. `framework/geometry.cpp:261` `glBindVertexArray`
5. `framework/geometry.cpp:270` `glBindBuffer`
6. `framework/geometry.cpp:273` `glBindBuffer`
7. `framework/geometry.cpp:275` `glBindVertexArray`
8. `framework/geometry.cpp:544` `glBindVertexArray`
9. `framework/geometry.cpp:557` `glBindBuffer`
10. `framework/geometry.cpp:560` `glBindVertexArray`
11. `framework/geometry.cpp:814` `glBindVertexArray`
12. `framework/geometry.cpp:826` `glBindBuffer`
13. `framework/geometry.cpp:829` `glBindBuffer`
14. `framework/geometry.cpp:831` `glBindVertexArray`
15. `framework/geometry.cpp:942` `glBindVertexArray`
16. `framework/geometry.cpp:950` `glBindBuffer`
17. `framework/geometry.cpp:954` `glBindVertexArray`
18. `framework/geometry.cpp:1098` `glBindVertexArray`
19. `framework/geometry.cpp:1111` `glBindBuffer`
20. `framework/geometry.cpp:1115` `glBindVertexArray`

_showing 20 of 240 sites; files represented here (category calls): framework/geometry.cpp (30), framebuffer/framebuffer.cpp (24), application/RuntimeVfxRenderVerification.cpp (22), framework/texture.cpp (22), renderer/vfx/VfxRenderer.cpp (22), renderer/EnvironmentRenderTargets.cpp (17), renderer/PBRDeferredClusteredLightGrid.cpp (12), renderer/PBRGBufferRenderTargets.cpp (12), renderer/PerObjectUniformBuffer.cpp (9), application/RuntimeSceneGeometrySourceVerification.cpp (7), mesh/instancedMesh.h (6), renderer/Bloom/Bloom.cpp (6), renderer/PBRDeferredTiledLightGrid.cpp (5), renderer/PostProcessPass.cpp (5), renderer/EnvironmentProfile.cpp (4), renderer/PBRDeferredLightingPass.cpp (4), renderer/PBRShadowAtlasRenderPass.cpp (4), renderer/DirectionalShadowRenderPass.cpp (3), renderer/IBLPrecomputePass.cpp (3), renderer/PBRDeferredLightBuffer.cpp (3), renderer/PointShadowRenderPass.cpp (3), framework/shader.cpp (2), renderer/IBLDebugPass.cpp (2), renderer/MeshDraw.cpp (2), renderer/PBRGBufferDebugPass.cpp (2), renderer/PBRGBufferPass.cpp (2), renderer/PBRShadowAtlasRenderTargets.cpp (2), renderer/PBRShadowResourceBinder.cpp (2), application/RuntimeNoOpRendererBackend.cpp (1), application/RuntimeVerificationCapture.cpp (1), renderer/FrameRenderState.cpp (1)_

### draw (Draw / Dispatch) - 11 calls

1. `renderer/Bloom/Bloom.cpp:73` `glDrawElements`
2. `renderer/Bloom/Bloom.cpp:123` `glDrawElements`
3. `renderer/MeshDraw.cpp:23` `glDrawElementsInstanced`
4. `renderer/MeshDraw.cpp:33` `glDrawElements`
5. `renderer/PBRDeferredClusteredLightGrid.cpp:423` `glDispatchCompute`
6. `renderer/PBRDeferredClusteredLightGrid.cpp:425` `glMemoryBarrier`
7. `renderer/PostProcessPass.cpp:25` `glBlitFramebuffer`
8. `renderer/PostProcessPass.cpp:108` `glDrawElements`
9. `renderer/vfx/VfxRenderer.cpp:810` `glDrawElements`
10. `renderer/vfx/VfxRenderer.cpp:825` `glDrawArraysInstanced`
11. `application/RuntimeVfxRenderVerification.cpp:691` `glDrawArrays`

### state (Pipeline State) - 370 calls

1. `renderer/vfx/VfxRenderer.cpp:76` `glCompileShader`
2. `renderer/vfx/VfxRenderer.cpp:123` `glAttachShader`
3. `renderer/vfx/VfxRenderer.cpp:124` `glAttachShader`
4. `renderer/vfx/VfxRenderer.cpp:125` `glLinkProgram`
5. `renderer/vfx/VfxRenderer.cpp:199` `glViewport`
6. `renderer/vfx/VfxRenderer.cpp:200` `glColorMask`
7. `renderer/vfx/VfxRenderer.cpp:203` `glEnable`
8. `renderer/vfx/VfxRenderer.cpp:207` `glDisable`
9. `renderer/vfx/VfxRenderer.cpp:209` `glBlendFuncSeparate`
10. `renderer/vfx/VfxRenderer.cpp:210` `glBlendEquationSeparate`
11. `renderer/vfx/VfxRenderer.cpp:213` `glEnable`
12. `renderer/vfx/VfxRenderer.cpp:217` `glDisable`
13. `renderer/vfx/VfxRenderer.cpp:219` `glDepthFunc`
14. `renderer/vfx/VfxRenderer.cpp:220` `glDepthMask`
15. `renderer/vfx/VfxRenderer.cpp:223` `glEnable`
16. `renderer/vfx/VfxRenderer.cpp:227` `glDisable`
17. `renderer/vfx/VfxRenderer.cpp:229` `glCullFace`
18. `renderer/vfx/VfxRenderer.cpp:230` `glFrontFace`
19. `renderer/vfx/VfxRenderer.cpp:377` `glEnableVertexAttribArray`
20. `renderer/vfx/VfxRenderer.cpp:378` `glVertexAttribPointer`

_showing 20 of 370 sites; files represented here (category calls): renderer/vfx/VfxRenderer.cpp (67), framework/texture.cpp (42), application/RuntimeVfxRenderVerification.cpp (32), renderer/RenderState.cpp (21), framework/shader.cpp (17), renderer/PBRGBufferPass.cpp (16), renderer/PBRDeferredClusteredLightDebugPass.cpp (11), renderer/PBRDeferredLightingPass.cpp (11), renderer/PBRDeferredTiledLightDebugPass.cpp (11), renderer/PBRGBufferDebugPass.cpp (11), renderer/FrameRenderState.cpp (10), renderer/IBLDebugPass.cpp (10), renderer/PBRShadowAtlasRenderPass.cpp (10), renderer/PostProcessPass.cpp (10), renderer/EnvironmentRenderTargets.cpp (9), renderer/PBRGBufferRenderTargets.cpp (9), application/RuntimeSceneGeometrySourceVerification.cpp (8), renderer/EnvironmentProfile.cpp (8), renderer/PointShadowRenderPass.cpp (8), application/RuntimeNoOpRendererBackend.cpp (6), renderer/DirectionalShadowRenderPass.cpp (6), renderer/PBRDepthPrepass.cpp (6), renderer/IBLPrecomputePass.cpp (5), renderer/PBRShadowAtlasRenderTargets.cpp (5), framebuffer/framebuffer.cpp (4), renderer/Bloom/Bloom.cpp (4), renderer/RendererGpuTimerQueryPool.cpp (4), mesh/instancedMesh.h (3), framework/geometry.cpp (2), application/RuntimeGraphicsLifecycle.cpp (1), application/RuntimeVerificationCapture.cpp (1), application/RuntimeViewport.cpp (1), renderer/renderer.cpp (1)_

### readback (Readback / Logs) - 17 calls

1. `renderer/vfx/VfxRenderer.cpp:84` `glGetShaderInfoLog`
2. `renderer/vfx/VfxRenderer.cpp:135` `glGetProgramInfoLog`
3. `renderer/vfx/VfxRenderer.cpp:454` `glGetQueryObjectiv`
4. `renderer/vfx/VfxRenderer.cpp:460` `glGetQueryObjectui64v`
5. `application/RuntimeSceneGeometrySourceVerification.cpp:3182` `glGetQueryObjectuiv`
6. `application/RuntimeSceneGeometrySourceVerification.cpp:3413` `glGetBufferSubData`
7. `application/RuntimeSceneGeometrySourceVerification.cpp:3599` `glGetBufferSubData`
8. `application/RuntimeVfxRenderVerification.cpp:459` `glReadPixels`
9. `application/RuntimeVfxRenderVerification.cpp:470` `glReadPixels`
10. `framework/shader.cpp:295` `glGetShaderInfoLog`
11. `framework/shader.cpp:304` `glGetProgramInfoLog`
12. `renderer/RendererGpuTimerQueryPool.cpp:293` `glGetQueryObjectiv`
13. `renderer/RendererGpuTimerQueryPool.cpp:301` `glGetQueryObjectui64v`
14. `application/RuntimeSolarSystemVerification.cpp:1857` `glGetUniformfv`
15. `application/RuntimeVerificationCapture.cpp:67` `glReadPixels`
16. `framework/geometry.cpp:205` `glGetBufferSubData`
17. `renderer/PBRDeferredClusteredLightGrid.cpp:439` `glGetBufferSubData`

### other (Query / Misc) - 117 calls

1. `framework/geometry.cpp:197` `glGetIntegerv`
2. `framework/geometry.cpp:201` `glGetBufferParameteriv`
3. `framework/geometry.cpp:255` `glGetAttribLocation`
4. `framework/geometry.cpp:256` `glGetAttribLocation`
5. `framework/geometry.cpp:257` `glGetAttribLocation`
6. `framework/geometry.cpp:258` `glGetAttribLocation`
7. `framework/geometry.cpp:537` `glGetAttribLocation`
8. `framework/geometry.cpp:538` `glGetAttribLocation`
9. `framework/geometry.cpp:539` `glGetAttribLocation`
10. `framework/geometry.cpp:540` `glGetAttribLocation`
11. `framework/geometry.cpp:541` `glGetAttribLocation`
12. `framework/geometry.cpp:807` `glGetAttribLocation`
13. `framework/geometry.cpp:808` `glGetAttribLocation`
14. `framework/geometry.cpp:809` `glGetAttribLocation`
15. `framework/geometry.cpp:810` `glGetAttribLocation`
16. `framework/geometry.cpp:811` `glGetAttribLocation`
17. `framework/geometry.cpp:935` `glGetAttribLocation`
18. `framework/geometry.cpp:936` `glGetAttribLocation`
19. `framework/geometry.cpp:937` `glGetAttribLocation`
20. `framework/geometry.cpp:938` `glGetAttribLocation`

_showing 20 of 117 sites; files represented here (category calls): framework/geometry.cpp (37), renderer/vfx/VfxRenderer.cpp (31), application/RuntimeSceneGeometrySourceVerification.cpp (11), application/RuntimeVfxPerfVerification.cpp (6), application/RuntimeVfxRenderVerification.cpp (6), application/RuntimeVerificationCapture.cpp (3), framebuffer/framebuffer.cpp (3), framework/shader.cpp (3), renderer/PBRGBufferPass.cpp (3), renderer/DirectionalShadowRenderPass.cpp (2), renderer/IBLPrecomputePass.cpp (2), renderer/PBRShadowAtlasRenderPass.cpp (2), renderer/PointShadowRenderPass.cpp (2), application/RuntimeGraphicsLifecycle.cpp (1), application/RuntimeSolarSystemVerification.cpp (1), mesh/instancedMesh.h (1), renderer/PBRGBufferRenderTargets.cpp (1), renderer/PBRShadowAtlasRenderTargets.cpp (1), wrapper/GL_ERROR_FIND.cpp (1)_

### delete (Delete / Release) - 57 calls

1. `renderer/vfx/VfxRenderer.cpp:86` `glDeleteShader`
2. `renderer/vfx/VfxRenderer.cpp:118` `glDeleteShader`
3. `renderer/vfx/VfxRenderer.cpp:126` `glDeleteShader`
4. `renderer/vfx/VfxRenderer.cpp:127` `glDeleteShader`
5. `renderer/vfx/VfxRenderer.cpp:137` `glDeleteProgram`
6. `renderer/vfx/VfxRenderer.cpp:356` `glDeleteProgram`
7. `renderer/vfx/VfxRenderer.cpp:531` `glDeleteQueries`
8. `renderer/vfx/VfxRenderer.cpp:537` `glDeleteBuffers`
9. `renderer/vfx/VfxRenderer.cpp:541` `glDeleteBuffers`
10. `renderer/vfx/VfxRenderer.cpp:545` `glDeleteBuffers`
11. `renderer/vfx/VfxRenderer.cpp:549` `glDeleteBuffers`
12. `renderer/vfx/VfxRenderer.cpp:553` `glDeleteVertexArrays`
13. `renderer/vfx/VfxRenderer.cpp:557` `glDeleteVertexArrays`
14. `renderer/vfx/VfxRenderer.cpp:561` `glDeleteProgram`
15. `renderer/vfx/VfxRenderer.cpp:565` `glDeleteProgram`
16. `application/RuntimeVfxRenderVerification.cpp:639` `glDeleteShader`
17. `application/RuntimeVfxRenderVerification.cpp:643` `glDeleteShader`
18. `application/RuntimeVfxRenderVerification.cpp:653` `glDeleteShader`
19. `application/RuntimeVfxRenderVerification.cpp:654` `glDeleteShader`
20. `application/RuntimeVfxRenderVerification.cpp:657` `glDeleteProgram`

_showing 20 of 57 sites; files represented here (category calls): renderer/vfx/VfxRenderer.cpp (15), application/RuntimeVfxRenderVerification.cpp (9), framework/geometry.cpp (7), renderer/PBRGBufferRenderTargets.cpp (7), framework/shader.cpp (3), renderer/EnvironmentRenderTargets.cpp (2), renderer/PBRDeferredClusteredLightGrid.cpp (2), renderer/PBRDeferredTiledLightGrid.cpp (2), renderer/PBRShadowAtlasRenderTargets.cpp (2), renderer/RendererGpuTimerQueryPool.cpp (2), application/RuntimeSceneGeometrySourceVerification.cpp (1), framebuffer/framebuffer.h (1), framework/texture.cpp (1), mesh/instancedMesh.h (1), renderer/PBRDeferredLightBuffer.cpp (1), renderer/PointShadowRenderPass.cpp (1)_

### context (Context (GLFW/GLAD)) - 48 calls

1. `application/Application.cpp:15` `glfwGetWindowUserPointer`
2. `application/Application.cpp:27` `glfwGetWindowUserPointer`
3. `application/Application.cpp:42` `glfwGetWindowUserPointer`
4. `application/Application.cpp:51` `glfwGetWindowUserPointer`
5. `application/Application.cpp:60` `glfwGetWindowUserPointer`
6. `application/Application.cpp:80` `glfwGetCursorPos`
7. `application/Application.cpp:97` `glfwInit`
8. `application/Application.cpp:98` `glfwWindowHint`
9. `application/Application.cpp:99` `glfwWindowHint`
10. `application/Application.cpp:100` `glfwWindowHint`
11. `application/Application.cpp:101` `glfwCreateWindow`
12. `application/Application.cpp:106` `glfwTerminate`
13. `application/Application.cpp:110` `glfwMakeContextCurrent`
14. `application/Application.cpp:112` `gladLoadGLLoader`
15. `application/Application.cpp:120` `glfwSetFramebufferSizeCallback`
16. `application/Application.cpp:121` `glfwSetWindowUserPointer`
17. `application/Application.cpp:123` `glfwSetKeyCallback`
18. `application/Application.cpp:124` `glfwSetMouseButtonCallback`
19. `application/Application.cpp:125` `glfwSetCursorPosCallback`
20. `application/Application.cpp:126` `glfwSetScrollCallback`

_showing 20 of 48 sites; files represented here (category calls): application/Application.cpp (24), application/RuntimeRhiOwnerVerification.cpp (12), application/RuntimeEditorLifecycle.cpp (5), tools/legacyExperiments/LegacyExperimentRunner.cpp (2), application/RuntimeEditorPanelCoordinator.cpp (1), application/RuntimeGuiHost.cpp (1), framework/texture.cpp (1), renderer/MaterialBinder.cpp (1), renderer/PBRObjectUniformBinder.cpp (1)_

