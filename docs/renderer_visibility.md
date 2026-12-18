# 通用可见性与多视角渲染接口

2026-12-18 · 基于 7e8ed0c 工作区 · 对应渲染提交计划 §5.3

## 一条约束

物体是否可见取决于当前视角。主相机看不到一棵树，画面中仍可能看得到树投在地面的影子。因此每个视角都要有自己的判断结果。任何一次剔除都不能修改场景树、物体的全局可见状态或编辑器选择集。

```mermaid
flowchart TD
    A[动画与场景更新] --> B[相机控制与世界更新]
    B --> C[准备依赖视角的实例数据]
    C --> D[RenderQueue 遍历场景]
    D --> E[全部不透明候选]
    D --> F[主相机 VisibilityView]
    G[Geometry 局部包围盒] --> H[Mesh 世界包围盒缓存]
    H --> F
    H --> I[方向光各级联视角]
    H --> J[点光源各面视角]
    E --> I
    E --> J
    I --> K[阴影深度与图集]
    J --> K
    F --> L[可见不透明队列]
    F --> M[可见透明队列按深度排序]
    L --> N[深度预通道 / GBuffer / 前向]
    M --> O[透明与大气通道]
```

## 接口及生命周期

| 接口 | 约定 |
|---|---|
| `Geometry::hasPositionBounds()` | 仅确认 CPU 已提供合法的三维位置范围。缺失时跳过裁剪，渲染队列不回读 GPU 顶点。 |
| `Mesh::worldBounds()` | 返回 Mesh 持有的世界轴对齐包围盒指针。空指针表示无法保证包住物体，应保留。调用者只在当前查询中借用。 |
| `VisibilityView(vp)` | 输入 OpenGL 裁剪空间的投影矩阵乘观察矩阵。每个相机、每层级联和点光源每一面独立创建。默认构造保留全部物体。 |
| `view.visible(mesh, stats)` | 对支持的材质执行世界包围盒测试。通过只说明可能可见。统计参数可省略。 |
| `view.intersects(bounds)`、`view.intersectsSphere(center, radius)` | 供分块、生成器及后续空间索引使用。所有输入均在世界空间。 |
| `RenderQueue::build(scene, camera)` | 清空并重建相机队列和阴影候选。一个队列保存一个相机的结果，多相机同时保留结果时各用一个队列。 |
| `getShadowCandidates()` | 保留相机裁剪前的所有不透明候选。后续由投影开关、材质和光源视角筛选，透明混合物体沿用原有排除规则。 |

局部中心为 c，半尺寸为 e。对仿射模型矩阵 M，世界中心为 M × (c,1)，世界半尺寸为 abs(M 的线性部分) × e。此公式覆盖父子变换、旋转、负缩放、非均匀缩放和剪切。每次查询使用物体已有的世界矩阵缓存，矩阵发生变化或调用 `setGeometry` 时重新计算世界包围盒。当前以几何位置数据创建后固定为前提。原地写入动态顶点时必须提供更新后的保守界或跳过剔除。

只有整个包围体落到某个视锥平面外才丢弃，并为相切误差预留余量。父物体的 Mesh 包围盒没有包含子树的承诺，父物体被剔除后仍会遍历子物体。透明队列在筛选后保持原有相机空间深度排序。深度测试继续负责逐像素遮挡。

## 新渲染通道如何接入

复用主相机的前向、延迟或深度通道可以读取现有 `getPbrOpacityObjects()` 等分组。需要独立视角的通道应从该通道完整的候选集开始。例如，一个新的深度视角可这样查询不透明候选。

```cpp
GLframework::VisibilityView view(projection * viewMatrix);
GLframework::VisibilityStats stats{};
for (const auto& mesh : queue.getShadowCandidates())
{
    if (mesh && mesh->getCastShadow() && view.visible(*mesh, &stats))
    {
        // Append to this view's own depth draw list.
    }
}
```

- **反射和多相机**　需要透明物体时从场景建立独立相机队列，单独排序。若可见实例已压缩到主相机专用缓冲，第二视角须使用独立数据流或完整实例集。
- **空间分区与 LOD**　可先用 `intersects` 筛选保守覆盖整块的界，再对保留对象做细筛和距离选择。普通 Mesh 的包围盒不能替代整棵子树的包围盒。
- **动态顶点和自定义材质**　`VisibilityView::usesModelPosition` 显式列出满足包围盒条件的材质。屏幕空间、天空盒、改写裁剪深度的大气、未知着色器和一般实例宿主会保留。新增材质需先证明所有顶点变换受界约束，再加入列表。
- **遮挡剔除**　可在视锥筛选之后基于各视角自己的深度数据继续缩小候选。当前未引入 Hi-Z、GPU 间接绘制、空间树或 LOD 策略。

## 小行星和阴影

`advanceSolarBodies` 推进天体，跟踪相机读取当前天体位置。控制器和世界更新后，`prepareView` 用最终相机执行 `prepareSolarBelt`，随后记录显示帧并提交渲染。原 `updateSolarSystem` 入口仍可一次完成两步。

默认关闭小行星投影时，保留第一阶段的包围球预筛、可见矩阵直装和紧凑上传。打开投影后，由于各通道共享一个实例缓冲，保留本组全部实例以保护画外投影者。此时 `beltVisibleInstances` 表示上传数量，可能超过主相机实际可见数。这个选择以多做变换和提交为代价。后续可以给每个光源视角单独压缩实例索引。

PBR 实例矩阵固定占据顶点属性 5–8。主场景、方向光和点光源共用相同列布局。普通不透明投影通过 `ShadowMeshDraw::drawOpaque` 设置实例开关，PBR 实例路径使用宿主模型矩阵乘实例矩阵。点光源的距离深度也使用同一个世界位置。其他自定义实例材质需要按各自布局补充投影路径。

## 观测与验收

`RendererFrameStats` 的 `cameraBoundsTested` 为接受包围盒测试的 Mesh 数量，`cameraBoundsRejected` 为其中丢弃数量，`cameraBoundsBypassed` 为直接保留数量。相机队列长度合计为 tested − rejected + bypassed。实例组按宿主计数。原 `shadowCasterCount` 保留不透明候选数口径。PBR 验证日志同时输出这四项。

`--verify-instanced-mesh` 含真实场景树、透明排序、相机转向、边界、负缩放、画外投影者、无界回退与队列重建用例。对两个阴影着色器，测试把宿主移到光源视野外，再用实例矩阵将几何移回视野中，使用 OpenGL 样本查询检查移入和移出。该查询只在验证模式执行。

在仓库根目录运行 `tools/verify_scene.ps1`、`tools/verify_pbr.ps1`，使用 `-Configuration Debug` 或 `-Configuration Release`。运行 `tools/verify_pbr_golden.ps1` 对照既有图像基线。太阳系须同时检查静态概览、跟踪相机及带小行星的视角。不同运行的带状场景少量像素可能变化，需要在相同二进制上复测并记录差异。

### 2026-12-18 本地验收

| 项目 | Debug x64 | Release x64 |
|---|---|---|
| 编译 | 通过 | 通过 |
| 场景和编辑器 | 36 种模式，44 次调用通过 | 36 种模式，44 次调用通过 |
| PBR 渲染 | 34/34 | 34/34 |
| PBR 基准图 | 3/3，按已有容差 | 3/3，按已有容差 |
| 方向光、点光源实例样本查询 | 移入均为 1，移出均为 0 | 移入均为 1，移出均为 0 |
| 太阳系 | 10/10 生成截图 | 10/10 生成截图 |

Debug 前向场景记录为 32 个物体通过包围盒测试流程，剔除 1 个，阴影候选仍有 32 个。此计数验证了队列分离，不能据此推算 FPS 收益。

太阳系 1280 × 720 验证预设中，两个版本的小行星带均上传 948/1200 个实例。每个版本有 8 张截图与工作区原留存图逐字节一致。带状场景及其计时模式首次 Debug 比较分别有 164、57 像素差异，各自追加两次 Debug 运行后均出现过与留存图逐字节一致的结果。Release 对应差异分别为 313、277 像素。留存图不等同于同一构建重新生成的严格基线。没有更新项目图像基线。

本机证据位于工作区 out 下的 Debug-vis-*、Release-vis-* 日志，vis-golden-report.md、vis-release-golden-report.md，以及 visibility-20261218 目录的 solar.csv 和 pixels.csv。未执行交互编辑器长时间漫游、独显对照或跨设备性能测试。
