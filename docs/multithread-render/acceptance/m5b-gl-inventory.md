# M5b GL 调用清单、静态资源审计与迁移分批（task-61）

- 仓库：`C:\Code\CodeOfC++\OpenGL_test\text2-refactor`；快照时间：2026-12-24 11:29–11:35（本机）。
- 快照基线：`HEAD = 8fd06b6 feat(rhi): 校验命令与资源代际（T12/T13）`，工作区含尚未提交的 M5a RHI 并行动作（`application/RuntimeRhiOwnerVerification.*`、`renderer/rhi/*`、`renderer/rhi/gl/*` 等）与本次 M5b 改动（`framework/texture.h`、`framework/texture.cpp`、`application/Application.cpp`）。
- 扫描脚本：`audit\run\m5b\gl_inventory_scan.ps1`；原始明细：`audit\run\m5b\gl_calls_raw.csv`（`File,Line,Fn` 共 996 行）；函数频次：`audit\run\m5b\gl_fn_totals.txt`；统计表生成器：`audit\run\m5b\gl_inventory_tables.ps1` → `audit\run\m5b\gl_inventory_tables.md`（本文件附录为其原文）。
- 复现：
  ```
  powershell -NoProfile -ExecutionPolicy Bypass -File audit\run\m5b\gl_inventory_scan.ps1
  powershell -NoProfile -ExecutionPolicy Bypass -File audit\run\m5b\gl_inventory_tables.ps1
  ```

## 0. 结论摘要

1. **规模**：源码中直接 GL/GLFW/GLAD 调用点共 **996** 处，分布在 **51** 个文件、**131** 个不同函数（已排除 `renderer/rhi/` 内的 RHI 实现、`third_party/`、`out/`、`x64/`、`audit/`、`Saved/` 等）。分类：**state 370（37.1%）**、**bind 240（24.1%）**、**other（查询类）117（11.7%）**、**create 74（7.4%）**、**upload 62（6.2%）**、**delete 57（5.7%）**、**context 48（4.8%）**、**readback 17（1.7%）**、**draw 11（1.1%）**。
2. **集中度**：前 10 个文件占 629 处（63.2%）：`renderer/vfx/VfxRenderer.cpp` 159、`framework/geometry.cpp` 104、`framework/texture.cpp` 88、`application/RuntimeVfxRenderVerification.cpp` 78、`framebuffer/framebuffer.cpp` 38、`renderer/EnvironmentRenderTargets.cpp` 38、`framework/shader.cpp` 35、`renderer/PBRGBufferRenderTargets.cpp` 34、`application/RuntimeSceneGeometrySourceVerification.cpp` 31、`application/Application.cpp` 24。
3. **构成**：生产运行时代码 852 处；验证/测试支撑代码（`application/Runtime*Verification.cpp`、`RuntimeNoOpRendererBackend.cpp`、`tools/legacyExperiments/LegacyExperimentRunner.cpp`）144 处；`legacy/OldTestCode.cpp` 整个函数体被块注释包裹，**活跃 GL 调用 0 处**（原始文本 141 处命中全部位于注释内，且没有任何外部调用者；已编译进 `text2.vcxproj:348` 但为空翻译单元）。
4. **静态/全局 GL 资源审计**（§2）：发现 2 个真实静态 GL 资源持有者——`Texture::mTextureCache`（`framework/texture.cpp:5`）与 `PointLightShadow::mSharedDepthTexture`（`light/shadow/pointLightShadow/pointLightShadow.cpp:4`），此前都会在 `main` 返回后的静态析构阶段、`glfwTerminate()` 之后直接执行 `glDeleteTextures` / `glDelete*`；另有 1 个静态局部 UBO 单例 `PerObjectUniformBuffer::getInstance()`（`renderer/PerObjectUniformBuffer.cpp:29-54`，无析构，退出不调用 GL 但泄漏 2 个 buffer）。本次在 `Application::destroy()` 中于 `glfwTerminate()` 之前调用 `Texture::releaseCache()`，并在 `~Texture()` 增加当前上下文守卫；其余静态 GL 句柄在上文有界描述并留给 B1/B2/B4 迁移批次处理。
5. **迁移分批**（§3）：按"资源原语 → 资源池/状态 → 绘制通道/VFX → 应用生命周期/验证"拆为 **B1（266 处 / 5 文件）→ B2（197 处 / 11 文件）→ B3（354 处 / 20 文件）→ B4（35 处生产 + 144 处验证/legacy）**，四批合计 996 处，无遗漏、无重复。B1 是所有后续批次的前置；每批完成后重跑 `gl_inventory_scan.ps1` 度量残余（目标：生产源码直接调用归零，仅余 `renderer/rhi/gl/GlExecutor.cpp` 与 T14 自建上下文等白名单）。

## 1. 范围、口径与分类规则

- **扫描范围**：`application`、`camera`、`engine`、`framebuffer`、`framework`、`legacy`、`light`、`materials`、`mesh`、`renderer`、`scene`、`tools`、`wrapper` + 仓库根目录的 `.cpp/.h/.hpp/.c/.cc`。
- **排除**：`renderer/rhi/`（M5a 已建立的 RHI 边界；其中 `gl/GlExecutor.cpp` 55 KB 是当前唯一合法的直接 GL 实现位置）、`third_party/`、`out/`、`x64/`、`build/`、`audit/`、`Saved/`。
- **剥注释/字符串**：`gl_inventory_scan.ps1` 内建状态机先剥离 `//`、`/* */`、字符串与字符字面量（保持行号不变），再做正则 `(?<![A-Za-z0-9_])(?<action>gl[A-Z][A-Za-z0-9]*|glfw[A-Z][A-Za-z0-9]*|glad[A-Z][A-Za-z0-9]*)\s*\(` 匹配。编码：先严格 UTF-8，失败回退 GBK(936)；文件为 UTF-16 的 0 个（已核对）。`GL_CALL(...)` 包装不改变内部 `gl*` 调用点，仍被计一次。
- **验证**：`legacy/OldTestCode.cpp` 原始 grep 有 141 处 `gl*` 命中，剥注释后为 0，与全文件位于 `/* … */`（L5–48、L49–447）的事实一致；`GL_CALL`/`glfw*`/`glad*` 均被正则覆盖。
- **分类定义**（`gl_inventory_tables.ps1` 的 `Get-Category`，判定顺序自上而下，`unclassified = 0`）：
  | 类别 | 规则 |
  |---|---|
  | context | 以 `glfw`/`glad` 开头 |
  | delete | `glDelete*` |
  | create | `glGenBuffers/glGenTextures/glGenVertexArrays/glGenFramebuffers/glGenQueries/glGenRenderbuffers/glCreateShader/glCreateProgram` |
  | upload | `glBufferData/glBufferSubData/glTexImage2D/glTexImage3D/glTexSubImage2D/glTexImage2DMultisample/glRenderbufferStorage/glGenerateMipmap/glShaderSource` |
  | bind | `glBind*` 与 `glActiveTexture/glUseProgram/glFramebufferTexture2D/glFramebufferTextureLayer/glFramebufferRenderbuffer` |
  | state | `glDrawBuffer/glDrawBuffers` 以及其余管线状态（`glEnable/glDisable/glViewport/glDepth*/glColorMask/glStencil*/glBlend*/glCullFace/glFrontFace/glClear*/glTexParameter*/glUniform*/glVertexAttrib*/glReadBuffer/glBeginQuery/glEndQuery/glAttachShader/glCompileShader/glLinkProgram/glPolygonOffset`） |
  | draw | `glDrawElements/glDrawArrays/glDraw*Instanced/glDispatchCompute/glBlitFramebuffer/glMemoryBarrier` |
  | readback | `glReadPixels/glGetBufferSubData/glGetQueryObject*/glGetUniformfv/glGetShaderInfoLog/glGetProgramInfoLog` |
  | other | `glGet*/glIs*/glCheckFramebufferStatus/glGetError/glFinish/glPixelStorei/glGetAttribLocation/glGetUniformLocation` |
- **快照漂移说明**：11:11 首扫为 983 处 / 50 文件 / 129 函数；11:29 重扫为 996 / 51 / 131，增量 = 本次 M5b 新增 `glfwGetCurrentContext`（`framework/texture.cpp:402`，+1）+ 并发中的 M5b T14 owner 校验代码 `application/RuntimeRhiOwnerVerification.cpp`（+12，11:14 落盘）。之后 e41-impl 若继续修改 `RuntimeRhiOwnerVerification.cpp` 或接线文件，数字会继续小幅变化——重跑上面两条命令即可刷新（脚本可重复执行，输出确定性排序）。
- **局限**：静态源码扫描，不含运行期拦截；函数指针/`dlsym`/运行时拼接不在统计内（当前代码无此模式）；不解析 `#if 0`；验证代码被计入并单列（144 处），迁移排期见 §3；`GL_CALL` 宏体（`wrapper/GL_ERROR_FIND.cpp` 的 `glGetError`）按调用点计入 other。

## 2. 静态/全局 GL 资源与关停链审计

### 2.1 发现清单

| # | 位置 | 资源/形态 | 退出期行为（修复前） | 处置 |
|---|---|---|---|---|
| 1 | `framework/texture.cpp:5` `Texture::mTextureCache`（`std::map<std::string, std::shared_ptr<Texture>>`，声明于 `framework/texture.h:111`） | 进程级静态缓存；装满于 `createTexture`（`texture.cpp:201-210`）与 `createTextureFromMemory`（`texture.cpp:217-225`） | 缓存中的 `Texture` 保持引用直到静态析构（`main` 返回后、`glfwTerminate()` 之后）→ `~Texture()` 在无上下文下调 `glDeleteTextures` | **已修复**：新增 `Texture::releaseCache()`（`texture.h:100`、`texture.cpp:395-398` 执行 `mTextureCache.clear()`），由 `Application::destroy()` 在 `glfwTerminate()` 之前调用（`application/Application.cpp:152`）；`~Texture()` 守卫改为 `if (mTexture != 0 && glfwGetCurrentContext() != nullptr)`（`texture.cpp:402`），即便仍有共享持有者在别处析构也不会无上下文调 GL |
| 2 | `light/shadow/pointLightShadow/pointLightShadow.cpp:4` `PointLightShadow::mSharedDepthTexture` | 类静态 `shared_ptr<Texture>`；由 `initializeSharedDepthTexture`（`pointLightShadow.cpp:39-44`）经 `Texture::createTexture2DArray(width,height,layers,0,GL_DEPTH_COMPONENT32F)` 创建，**不进入** `mTextureCache`；唯一初始化调用在 `tools/sceneSetup/SceneSetup.cpp:40`（1024×1024×2）；读取点 `pointLightShadow.cpp:49-52`、`renderer/ShadowResourceBinder.cpp:49-50`（未判空解引用）、`renderer/PointShadowRenderPass.cpp:39` | 静态 `shared_ptr` 在退出期析构 → `~Texture()` 在上下文销毁后 `glDeleteTextures` | **守卫兜底**（`texture.cpp:402` 检查失败即跳过；GL 对象随上下文销毁回收）。残余：静态生命周期仍在，建议 B2 把所有权移交 RHI/渲染器并在 shutdown 显式释放（可加 `PointLightShadow::resetSharedDepthTexture()` 接入关停链）后再移除兜底；实例成员 `mRenderTarget`（建/删见 `pointLightShadow.cpp:10/30/35-36`）属实例生命周期，不在静态问题内 |
| 3 | `renderer/PerObjectUniformBuffer.cpp:29-54` `PerObjectUniformBuffer::getInstance()` | 静态局部单例 `static PerObjectUniformBuffer instance;`（L31）；`ensureInitialized()`（L35-52）经 `glGenBuffers` 创建 `mObjectBuffer`（L42）与 `mFrameBuffer`（L47）并 `glBindBufferBase` | 头文件 `renderer/PerObjectUniformBuffer.h` 仅 `unsigned int mObjectBuffer/mFrameBuffer; bool mInitialized`，无析构/`reset` → 静态析构不调 GL（**不崩溃**），但 2 个 UBO 从不 `glDeleteBuffers`（上下文销毁前泄漏；且若未来加析构会立刻变成问题 #1/#2 同类） | 归属债：B2 将 UBO 创建/上传迁入 RHI，并给单例加显式 `shutdown()`（在 `cleanup`/`destroy` 链中于 `glfwTerminate` 前调用）；本次不改（非崩溃路径，超出最小修复） |
| 4 | `application/Application.cpp:10` `Application::mInstance`（`getInstance()` L66-70 `new Application()`） | 永不 delete 的进程单例；`Application` 仅窗口/尺寸/回调字段 | 无 GL 对象；退出无析构动作 | 无需处理；`destroy()`（L150-153）现为关停链中 `releaseCache()` → `glfwTerminate()` 的执行点 |
| 5 | `legacy/OldTestCode.cpp:20`（`GLuint vbo{0}, ebo{0}` 等） | 文件作用域 GL 句柄 + 17 个演示函数 | 整个函数体位于块注释（`/*` L5…`*/` L48；`/*` L49…`*/` L447），编译为空翻译单元；`text2.vcxproj:348` 仍列入编译；外部无任何调用者 | **非活跃**；建议后续 legacy 清理直接删除文件并从工程移除（不是迁移对象） |
| 6 | `engine/serialization/MaterialFieldRegistry.cpp:683,714` `static const std::shared_ptr<Texture> empty;` | lambda 内静态空 `shared_ptr`（类型不匹配时的只读缺省返回值） | 默认构造、恒为空 → 析构时 `mTexture == 0`，不进入 GL 分支 | 无害；迁移时若 `~Texture` 被 RHI 句柄化需保持空值短路 |
| 7 | `application/RuntimeRhiOwnerVerification.cpp:294` `if (glfwReady) glfwTerminate();` | T14 验证自建隐藏窗口的清理（验证代码；自有 `glfwInit/glfwCreateWindow/glfwMakeContextCurrent` 生命周期，见同文件 L286-293） | 与生产关停链隔离 | 保留为 RHI/owner 验证的独立上下文；其 L59-60 注释 "static-cache-exit" 指 RHI executor 自身静态缓存的 13 个调用应返回 `OwnerShutdown` 且不触达 GL，**不是** `Texture::mTextureCache`；两者不得混淆 |
| 8 | `wrapper/GL_ERROR_FIND.cpp`（`glGetError`）与 `core.h` 的 `GL_CALL` | 调试宏/错误读取器 | 非资源 | 随 B4/错误通路并入 RHI 错误查询即可 |

### 2.2 关停链（修复后）

```
main.cpp:5
  → RuntimeApplicationEntry::run
    → RuntimeBootstrapper::run (application/RuntimeBootstrapper.cpp:5；帧循环 L19)
        → callbacks.cleanup()  (L22-25)
            → RuntimeApplicationShutdownCleanupBridge::cleanup (application/RuntimeApplicationShutdownCleanupBridge.cpp:14)
                 releaseVfxResources(renderResources)      L28  // VFX GL 对象在上下文有效时释放
                 reportRendererSubsystemCleanup(...)       L29
                 cleanupRuntimeContext(state)              L34
                 shutdownEngine(state)                     L35
        → callbacks.destroy()  (L27-29)
            → RuntimeApplicationShutdownDestroyBridge::destroy
                → RuntimeWindowLifecycle::destroy() (application/RuntimeWindowLifecycle.cpp:292-296)
                    → GL_APP->destroy() (application/Application.cpp:150-153)
                         GLframework::Texture::releaseCache();  L152  // 清空 mTextureCache → 在上下文有效时 glDeleteTextures
                         glfwTerminate();                      L153  // 此后 ~Texture 的 glfwGetCurrentContext()==nullptr 守卫生效
```

- 修复前：`mTextureCache` 只在静态析构阶段释放（`glfwTerminate` 之后）→ `glDeleteTextures` 无当前上下文调用，且 `~Texture` 无法区分。
- 修复后：缓存内纹理在 `glfwTerminate()` **之前**被清空并正常 `glDeleteTextures`；仍被其它对象（材质/场景/`PointLightShadow::mSharedDepthTexture` 等非缓存纹理）持有的 `Texture` 若在上下文销毁后才析构，守卫 `glfwGetCurrentContext() != nullptr` 使其安全跳过 GL 调用；缓存被清空后若再创建，会在当前上下文下重新生成（单线程运行期无并发创建）。
- 其他 `glfwTerminate` 点：`Application.cpp:106`（`glfwCreateWindow` 失败分支，此时尚未创建任何纹理缓存，无需 `releaseCache`）、`RuntimeRhiOwnerVerification.cpp:294`（T14 自有窗口，见 #7）。

### 2.3 残余风险

- `PointLightShadow::mSharedDepthTexture` 仍为进程级静态 `shared_ptr`；本次由守卫兜底避免退出期无上下文 GL 调用，但 GL 名称在上下文销毁时回收、不经过显式 `glDeleteTextures`。迁移 B2 应消除该静态所有权。`PointLightShadow::initializeSharedDepthTexture` 若在 `Application::destroy()` 之后被调用会创建无主纹理——当前只由 `SceneSetup.cpp:40` 在启动期调用，无此路径。
- `PerObjectUniformBuffer` 单例 2 个 UBO 泄漏直到上下文销毁（非崩溃、非退出期 GL）；B2 加显式关闭。
- 守卫依赖 `glfwGetCurrentContext()`（线程本地当前上下文）；当前运行期单线程且所有 `Texture` 析构发生在主线程/上下文存在期间，未发现跨线程析构路径。若未来后台线程持 `shared_ptr<Texture>`，应在上下文有效时把析构收敛回主线程或将删除动作交给 RHI 退休队列。
- 本清单为源码静态统计，不替代运行期回归；验证证据见 §4。

## 3. 迁移批次 B1–B4

### 3.1 批次总览（996 处全覆盖）

| 批次 | 主题 | 调用点 | 文件数 | 含哪些文件（调用数） |
|---|---|---:|---:|---|
| **B1** | 框架资源原语（几何/纹理/着色器/FBO） | 266 | 5 | `framework/geometry.cpp` 104、`framework/texture.cpp` 88、`framebuffer/framebuffer.cpp` 38、`framework/shader.cpp` 35、`framebuffer/framebuffer.h` 1 |
| **B2** | 渲染目标/资源池/状态与 UBO | 197 | 11 | `renderer/EnvironmentRenderTargets.cpp` 38、`renderer/PBRGBufferRenderTargets.cpp` 34、`renderer/PBRDeferredClusteredLightGrid.cpp` 23、`renderer/RenderState.cpp` 21、`renderer/EnvironmentProfile.cpp` 16、`renderer/PerObjectUniformBuffer.cpp` 15、`renderer/PBRShadowAtlasRenderTargets.cpp` 13、`renderer/PBRDeferredTiledLightGrid.cpp` 11、`renderer/FrameRenderState.cpp` 11、`renderer/RendererGpuTimerQueryPool.cpp` 9、`renderer/PBRDeferredLightBuffer.cpp` 6 |
| **B3** | 绘制通道 / VFX / 网格 / 材质绑定 | 354 | 20 | `renderer/vfx/VfxRenderer.cpp` 159、`renderer/PBRGBufferPass.cpp` 21、`renderer/PostProcessPass.cpp` 17、`renderer/PBRShadowAtlasRenderPass.cpp` 16、`renderer/PBRDeferredLightingPass.cpp` 15、`renderer/PointShadowRenderPass.cpp` 15、`mesh/instancedMesh.h` 15、`renderer/PBRGBufferDebugPass.cpp` 13、`renderer/Bloom/Bloom.cpp` 12、`renderer/IBLDebugPass.cpp` 12、`renderer/DirectionalShadowRenderPass.cpp` 11、`renderer/IBLPrecomputePass.cpp` 11、`renderer/PBRDeferredClusteredLightDebugPass.cpp` 11、`renderer/PBRDeferredTiledLightDebugPass.cpp` 11、`renderer/PBRDepthPrepass.cpp` 6、`renderer/MeshDraw.cpp` 4、`renderer/PBRShadowResourceBinder.cpp` 2、`renderer/MaterialBinder.cpp` 1、`renderer/PBRObjectUniformBinder.cpp` 1、`renderer/renderer.cpp` 1 |
| **B4** | 应用生命周期 / UI / 捕获 / 验证与 legacy | 35 生产 + 144 验证 | 7 + 8 | 生产：`application/Application.cpp` 24、`application/RuntimeEditorLifecycle.cpp` 5、`application/RuntimeGraphicsLifecycle.cpp` 2、`application/RuntimeEditorPanelCoordinator.cpp` 1、`application/RuntimeGuiHost.cpp` 1、`application/RuntimeViewport.cpp` 1、`wrapper/GL_ERROR_FIND.cpp` 1。验证/工具：`application/RuntimeVfxRenderVerification.cpp` 78、`application/RuntimeSceneGeometrySourceVerification.cpp` 31、`application/RuntimeRhiOwnerVerification.cpp` 12、`application/RuntimeNoOpRendererBackend.cpp` 7、`application/RuntimeVfxPerfVerification.cpp` 6、`application/RuntimeVerificationCapture.cpp` 6、`application/RuntimeSolarSystemVerification.cpp` 2、`tools/legacyExperiments/LegacyExperimentRunner.cpp` 2 |
| 合计 | | **996** | **51** | 无重叠；`legacy/OldTestCode.cpp` 活跃调用 0，不计入 |

> 注：`renderer/rhi/`（`Commands.*`、`ResourceRegistry.*`、`gl/GlExecutor.*`）是已迁移层，不在 996 内；其自身 GL 实现是目标终态位置。`tools/` 下仅 `LegacyExperimentRunner.cpp` 有直接调用（2 处 `glfw*`）。

### 3.2 B1 — 框架资源原语（266 处 / 5 文件）【先行，阻塞 B2/B3】

- **范围**：`framework/geometry.cpp`（104：17 create/10 upload/30 bind/2 state/1 readback/37 other/7 delete）、`framework/texture.cpp`（88：10 create/12 upload/22 bind/42 state/1 delete/1 context）、`framebuffer/framebuffer.cpp`（38：7 create/24 bind/4 state/3 other）+ `framebuffer/framebuffer.h`（1：delete）、`framework/shader.cpp`（35：5 create/3 upload/2 bind/17 state/2 readback/3 other/3 delete）。
- **目标**：把 VBO/VAO/EBO 创建上传、2D/3D/数组/多重采样纹理创建与参数、着色器编译链接、FBO/RBO 创建绑定完整纳入 RHI `ResourceRegistry` + `GlExecutor`；`Texture::mTextureCache` 的归属移交 RHI（或由 RHI shutdown 驱动 `releaseCache`，并把第 2.1 节 #1 的守卫降级为纯防御）；`glGetAttribLocation`/`glGetUniformLocation`（`geometry.cpp`/`shader.cpp`）走命令表查询；`glGetShaderInfoLog/glGetProgramInfoLog` 的编译诊断走 readback 通道。
- **关键风险**：`glTexParameteri` 等 68 处参数状态；`glGetAttribLocation` 38 处（VBO 布局/属性绑定语义）；FBO attachment 组合（MSAA/深度/数组层）；shader 编译失败时的日志读取与对象销毁。
- **验收**：T01/T04 证据字节级不变（manifest 字段/顺序）、T14 的 `static-cache-exit` 与 create/retire 断言继续通过；`gl_inventory_scan.ps1` 中 5 个文件计数归零（或仅余白名单宏）。

### 3.3 B2 — 渲染目标/状态/资源管理器（197 处 / 11 文件）

- **目标**：RenderTarget 系列（Environment/PBRGBuffer/PBRShadowAtlas/PBRDeferredLightBuffer）经 RHI 创建与退休；`RenderState`/`FrameRenderState`/`EnvironmentProfile` 合并为 RHI 状态命令快照；`RendererGpuTimerQueryPool` 的 query 创建/读取走 RHI；`PBRDeferredClusteredLightGrid`/`PBRDeferredTiledLightGrid` 的 compute + UBO 走 RHI；`PerObjectUniformBuffer` 静态单例增加显式 `shutdown()` 并接入关停链（释放 `mObjectBuffer`/`mFrameBuffer`，消除 2.1#3 泄漏）。
- **关键风险**：状态快照与 draw 次序的等价性（T02 trace/T03 GPU 时序）；query 计时读回（`glGetQueryObject*` 属 readback）；RenderTarget 尺寸变化时的重建（create/delete 均衡）；`PerObjectUniformBuffer::ensureInitialized` 的多处调用点（`PerObjectUniformBuffer.cpp:58,76` 等）在关闭后不得再调用。
- **验收**：T01–T03 通过；T14 owner/退休/无泄漏通过；扫描后这 11 个文件计数归零、`PointLightShadow::mSharedDepthTexture` 可改为实例/渲染器所有权。

### 3.4 B3 — 绘制通道/VFX/网格/材质绑定（354 处 / 20 文件）

- **目标**：消除 renderer 内的直接 `glBind*/glEnable/glDisable/glDraw*/glUniform*/glBlitFramebuffer`；PBR passes（GBuffer/DepthPrepass/DeferredLighting/ShadowAtlas/PointShadow/DirectionalShadow）、Bloom/PostProcess、IBL（Precompute/Debug）、Debug passes、`MeshDraw`/`mesh/instancedMesh.h`、`MaterialBinder`/`PBRObjectUniformBinder`/`PBRShadowResourceBinder` 全部改用 RHI 命令表录制 + `GlExecutor` 提交；`VfxRenderer.cpp`（159：67 state、31 other、22 bind、15 delete、9 create/upload、4 readback、2 draw）的 compute 调度、粒子实例化绘制与纹理/缓冲生命周期迁入 RHI，并与 `releaseVfxResources`（关停链 L28）对齐。
- **关键风险**：VFX 的 compute + `glMemoryBarrier`（`VfxRenderer.cpp`/T05/T06 行为）、粒子 draw 的实例化数据上传（与 B1 `instancedMesh`/`geometry` 协同）、`glBlitFramebuffer`（PostProcessPass）与 MSAA resolve 语义、uniform 设置与材质绑定次序（T02 trace 稳定性）、大量 debug pass 的状态泄露。
- **验收**：T01–T14 全部通过；`get draw` 类别仅余 `renderer/rhi/gl/GlExecutor.cpp` 内实现；T06 四路矩阵对比与 M2 基线一致；扫描后 20 个文件计数归零。

### 3.5 B4 — 应用生命周期/UI/捕获与验证代码（35 生产 + 144 验证）

- **目标**：`Application.cpp` 的 GLFW/GLAD 上下文初始化与关闭统一走 RHI device/owner（把 `Texture::releaseCache()` 与 `glfwTerminate()` 纳入同一个 shutdown 顺序，T14 自有窗口保留隔离）；`RuntimeEditorLifecycle`/`RuntimeGraphicsLifecycle`/`RuntimeEditorPanelCoordinator`/`RuntimeGuiHost`/`RuntimeViewport` 的 GL 帧缓冲/清除/视口切换迁入 RHI；`wrapper/GL_ERROR_FIND.cpp` 的 `glGetError` 改走 RHI 错误查询；验证代码（8 文件 144 处）逐项改走 RHI 或在 RHI/owner 验证中显式豁免并注释；删除 `legacy/OldTestCode.cpp`（0 活跃调用）与从工程摘除。
- **关键风险**：T14 是"真实 GL 设备所有者"验证，其自建上下文/销毁是 RHI 合法边界，迁移时应保留隔离而非并入生产关停链；`RuntimeVerificationCapture`/`RuntimeVfxRenderVerification` 直接读回像素（`glReadPixels`），需 RHI readback 通道先就绪（可随 B3 的 RHI 退休/readback 能力配合）。
- **验收**：T04/T05/T14 通过；`glfwInit/glfwCreateWindow/glfwMakeContextCurrent/glfwTerminate` 仅出现在 `Application.cpp`（待 B4 迁走后仅 RHI device 与 T14 自建窗口）与 `RuntimeRhiOwnerVerification.cpp`；扫描残余仅 `renderer/rhi/gl/GlExecutor.cpp`（边界内）与白名单。

### 3.6 批次依赖与执行建议

1. **B1 先行**：所有渲染目标、passes、VFX 都通过 `geometry/texture/shader/framebuffer` 创建与绑定资源；B1 的句柄/命令接口稳定后 B2 与 B3 可按文件并行（B2 先于/并行于 B3；B3 内部可按 pass 粒度拆分）。
2. **B4 与 B1 部分并行**：`Application.cpp` 的上下文/关停顺序调整独立；验证代码迁移依赖 B1–B3 的 RHI 接口就绪后收尾；`OldTestCode.cpp` 删除可立即做（零依赖）。
3. **每批完成门禁**：`gl_inventory_scan.ps1` 重扫 + `audit\build_locked.ps1`（Debug/Release）+ 对应 frame 验证（T01–T14，`tools\verify_frame_pipeline.ps1 -SkipBuild` 按批选择模式），并保留 manifest 作为证据；迁移期间不改变 `--verify-frame-pipeline` 断言格式与 `FrameCheck`/统计行契约（scene/view/rhi_evidence 持续校验）。
4. **度量目标**：996 →（B1）730 →（B2）533 →（B3）179 →（B4 生产 35 归零，验证 144 归零或白名单）→ 0/白名单；每步可量化回退。

## 4. 本次修复与验证记录

### 4.1 源码改动（最小 hunk；仅 3 文件）

| 文件 | 改动 | 行号（当前） |
|---|---|---|
| `framework/texture.h` | 新增 `static void releaseCache();`（public，`getLayerCount()` 之后） | L99 注释、L100 声明 |
| `framework/texture.cpp` | 新增 `void GLframework::Texture::releaseCache() { mTextureCache.clear(); }`；`~Texture()` 守卫改为 `mTexture != 0 && glfwGetCurrentContext() != nullptr` | L395-398（定义）、L400-407（析构）、L402（守卫） |
| `application/Application.cpp` | 新增 `#include "framework/texture.h"`；`Application::destroy()` 在 `glfwTerminate()` 前调用 `GLframework::Texture::releaseCache()` | L4（include）、L150-153（`destroy`；L152 `releaseCache()`、L153 `glfwTerminate()`） |

- 文件保持原编码与换行：`texture.h`/`texture.cpp` 为 GBK(936)、无 BOM、CRLF（`texture.cpp` 原有 1 个孤立 LF 未触碰）；`Application.cpp` 为 UTF-8 无 BOM、原有 CRLF+孤立 LF 混合保持；均以 Latin1 字节保持方式落盘并核对 `git diff --stat`（`texture.h +2`、`texture.cpp +6/-1`、`Application.cpp +2`）。
- 未改动任何其它文件（`text2.vcxproj*`、验证脚本、文档、engine/serialization 等均未触碰）。

### 4.2 构建与回归证据（Release）

1. **Release 构建**：`audit\build_locked.ps1 -Configuration Release` 成功（MSBuild，全局 `Global\text2-msbuild-lock`），产物 `x64\Release\text2.exe` 于 2026-12-24 11:23 左右生成。
2. **T04 冒烟**（`f56-m5b-cache-smoke`）：
   ```
   powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -Modes time -Cases T04 -RunId f56-m5b-cache-smoke -SkipBuild
   ```
   输出：
   ```
   Started process 43088
   Process exited 0
   Evidence checked Ok
   Frame verification Ok - vectors=ok subchecks=8 check=T04/time/clocks - C:\Code\CodeOfC++\OpenGL_test\text2-refactor\audit\run\frame\f56-m5b-cache-smoke\Release\single\time\T04\manifest.json
   ```
3. **完整 time 模式回归**（`f56-m5b-cache-time`，T04+T05+T06 4 子运行，同一 Release exe，`-SkipBuild`，不并发构建）：
   ```
   powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_frame_pipeline.ps1 -Configuration Release -Modes time -RunId f56-m5b-cache-time -SkipBuild
   ```
   输出摘要（进程/证据全部 exit 0、Ok）：
   - `T04`：`Frame verification Ok - vectors=ok subchecks=8 check=T04/time/clocks`
   - `T05`：`Frame verification Ok - vectors=ok subchecks=6 check=T05/time/samples`
   - `T06 exact-impact/exact-escape/smooth-impact/smooth-escape`：各自 `Ok`；`Frame comparison impact Ok - commonTicks=1730 eventMismatches=0 smoothShiftPairs=496 maxSmoothShift=0.75566 integerUMatches=496 maxIntegerUAnchorDelta=0`、`escape … maxSmoothShift=1.206748 …`；汇总 `Frame verification Ok - T04=Ok;T05=Ok;T06=Ok - …\audit\run\frame\f56-m5b-cache-time`
   - 退出码 0。
4. **清单/统计复现**：`gl_inventory_scan.ps1`（11:29 重扫：`total calls: 996; files with calls: 51`；函数频次写入 `gl_fn_totals.txt`）→ `gl_inventory_tables.ps1`（`wrote …\gl_inventory_tables.md (16650 chars); calls=996 files=51 distinct=131 unclassified=0`）。
5. 说明：lead 在 11:28 后启动自己的 Release/Debug 构建与全量回归；本次 smoke/time 回归在其构建之前完成（11:26–11:29），二者无并发写源码（本任务只改 3 个源码文件，已冻结）。后续若 T14/全量回归通过，以 lead 的 manifest 为准并入验收。

## 5. 边界与未覆盖项

- **未做**：PointLightShadow 静态纹理所有权迁移、PerObjectUniformBuffer 显式释放、`legacy/OldTestCode.cpp` 删除（均为后续批次项，不在本次最小修复范围）；B1–B4 仅给出清单/批次方案与验收门禁，未执行迁移代码。
- **未做运行期 GL 调用插桩**：清单为源码静态统计；`#if 0`、宏展开后的多重调用、间接调用不计；运行期真实调用次序以 T01/T02 trace 证据为准。
- **并发工作区漂移**：`application/RuntimeRhiOwnerVerification.cpp`（12 处）及其接线可能被 e41-impl 继续修改；以重跑 `gl_inventory_scan.ps1` 的结果为准（脚本幂等、排序确定）。
- **验证环境**：T04/T05/T06 在 Release 下通过；未在本次任务内重跑 Debug 全套与 T01–T03/T07–T14（由 lead 统一全量回归）；`audit\build_locked.ps1` 会终止占用 exe 的 `text2` 进程，后续迁移批次的并行构建需遵守同一全局锁。
- **`GL_CALL` 宏**：调试期在每次 GL 调用后读 `glGetError`；迁移时该宏语义应保留为 RHI 错误查询，不在本次改动内。

---

## 附录：自动生成统计表（`gl_inventory_tables.md` 原文，节标题降一级）

### A. Overview

- Calls: **996**
- Files with calls: **51**
- Distinct functions: **131**
- Categories: 9

### B. Category totals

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

### C. File x Category matrix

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

### D. Top-20 call sites per category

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

