# 07　接口契约 v1.1

[项目设计书](../README.md) · [时序](02-design.md) · [验收](06-verification.md) · [调用现场](08-source-map.md)

本文件是拟新增边界的 C++20 签名草案，尚无对应实现。签名省略命名空间和前置声明。数据协议放在 `GL_FRAME`，运行时编排仍在 `GL_RUNTIME`，GL 实现留在渲染后端。通用头文件不包含 GLFW、GLAD、ImGui、Actor、Mesh 或编辑器实现头。现有数学值允许 GLM，明确列向量、列主序和现有投影约定。文件位置见 08。

## C01　运行参数和兼容矩阵

| 拟新增参数 | 取值与默认 | 行为 |
|---|---|---|
| `--render-execution=single\|threaded` | single | 明确请求 threaded 且能力缺失则在跑帧前返回 Unsupported。无隐式 fallback |
| `--render-sampling=exact\|smooth` | exact | 独立控制表现。原有验证固定 exact，新时间夹具可显式对照 |
| `--frame-trace=off\|cpu\|gpu` | off | gpu 包含 CPU 与异步查询，查询不兼容时记录原因，必测 GPU 模式不得静默通过 |
| `--verify-frame-pipeline=<mode>` | 未提供则不运行 | 06 定义模式。与已有 --verify-* 主模式互斥。无效值或重复定义退出 2 |

启动日志必须含 requested、effective、sampling、trace、backend、contextOwner、caps 和 reason。single 支持全部基线场景。threaded 首批支持普通编辑器默认前向及其 VFX、太阳系场景、对应专用验证。延迟、试验后端、未适配的 Pass 和旧验证器先 single-only。切换配置前先预检，运行中不支持的选项拒绝并保留旧状态。no-op 后端有 GL 调用，不作无设备替身。

## C02　身份、时间和观测

~~~cpp
using Id = std::uint64_t;
using Ns = std::int64_t;
struct Ticket {
    Id frameId, sceneEpoch, surfaceEpoch, publicationSeq;
    bool operator==(const Ticket&) const = default;
};
struct Stamp { Id documentGeneration, stateRevision, operationSerial, projectionVersion; };
struct FrameTime {
    Ns sampledAt, rawElapsed;
    double gameDt, worldTime, sampleTime;
    std::int64_t tick;
    bool paused, clamped, reset;
};
struct FrameHeader {
    Ticket ticket; Stamp world; FrameTime time;
    Id firstInput, lastInput, vfxGeneration, previewToken;
};
FrameTime deriveTime(const ClockInput& input, const ClockState& previous);
Sample sampleFlight(const FlightInput& input, const FrameTime& time);
void recordSpan(const TraceSpan& span);
bool attachGpu(const GpuSample& sample);
~~~

时间输入含当前/前次单调读数、暂停、变速、时钟原点和验证帧序。派生函数无副作用，GT 在接受更新后只提交一次。Sample 包含有效性、计划键、连续位置与是否重置。Tick 非负，未激活体另用有效位。ID 从 1 递增，双零 input 表示无输入。回绕前拒绝新工作。

TraceSpan 含 runId、frameId、viewId、stage、thread、beginNs、endNs、waitReason。最少记录 Poll、AcquireWait、InputBatch、World、Extract、Publish、ConsumeWait、Prepare、Encode、Execute、PageWait、UI、Capture、Swap、Receipt。未嵌套区段才求和。GpuSample 用发起时的 runId、frameId、viewId、pass、持续纳秒与状态，不按回读帧归属。attachGpu 对未知、重复、过期返回 false 并累计原因。未到结果保持 pending，关机后显式 missing。GPU 时间不与 CPU 纳秒相减。

## C03　所有权与渲染投影

~~~cpp
struct ProxyKey { Id sceneEpoch, stableId, generation; };
enum class Kind { Mesh, Texture, Pipeline, Material, Buffer, Target };
struct Handle { Kind kind; std::uint32_t slot, generation; };
template<class T> using Frozen = std::shared_ptr<const T>;
struct SceneDelta {
    Id epoch, baseSeq, nextSeq;
    bool full;
    std::vector<ProxyChange> changes;
};
struct FramePacket {
    FramePacket() = default;
    FramePacket(const FramePacket&) = delete;
    FramePacket& operator=(const FramePacket&) = delete;
    FramePacket(FramePacket&&) noexcept = default;
    FramePacket& operator=(FramePacket&&) noexcept = default;
    FrameHeader header;
    SceneDelta scene;
    std::vector<ViewData> views;
    Frozen<FrameBlocks> blocks;
    ResourceLeases leases;
};
Result<FramePacket> extract(const ExtractionInput& src, Ticket ticket);
Status apply(RenderScene& target, const SceneDelta& batch);
Result<PreparedView> prepareView(const RenderScene& scene, const FramePacket& packet, Id viewId);
~~~

`ExtractionInput` 仅在 GT 栈上借用投影和会话。extract 在最终相机、模拟、World 及预览选定后执行。UI 确认的场景改动排入下一轮。提取失败保留脏范围。包独占可移动，禁止浅拷贝。Frozen 要求传递闭包内没有可写别名、懒缓存或 GL 析构，冻结块无回指 GT。最后一个 CPU 引用释放只送退役通知。

| 类型 | 最小字段及约束 |
|---|---|
| ProxyChange | Create/Update/Remove，ProxyKey、稳定遍历序、mask。创建需完整值，更新至多每字段一次，删除后重建换代；先规范化再发布 |
| RenderProxy | world、normal、世界包围体及有效位，mesh/material 句柄与版本，绘制层、混合、投影、实例批键。无包围体保守保留 |
| ViewData | viewId、视图和投影矩阵、世界眼位、near/far、投影类型、像素矩形、灯光与阴影视角、后处理及 Pass 配置版本 |
| FrameBlocks | 只读实例源、当前时间、本帧变换、冻结特效、额外不透明代理、UI 数据、需上传的值、可选捕获请求 |
| PreparedView | 视角私有可见索引、透明稳定序、各阴影候选、实例矩阵、VFX ViewPacket 和统计。不可修改其他视角 |
| ResourceLeases | 对句柄版本的有效使用权，上传失败/取消/完成均归还一次。资源引用不能由槽号裸查当前版本 |

全量仅允许新代 baseSeq=0、nextSeq=1。增量 epoch 必须一致，baseSeq=已应用序号，nextSeq=baseSeq+1，且与票据对应。批次预检键、数值有限性、依赖、容量和版本，成功后原子发布，失败时目标摘要不变。静态空包也有序号。不可回放的错误停止该代，GT 重新提取全量后恢复。未发布取消允许重用 publicationSeq，frameId 永不重复。冻结时读脏标记水位，成功发布只清除该水位以前对应的版本，更晚编辑不得丢失。

## C04　有界交接

~~~cpp
enum class Mode { Single, Threaded };
enum class End { Swapped, Captured, SkippedSurface, Cancelled, Failed };
struct Receipt {
    Ticket ticket; Stamp world; End end; Status status;
    Ns completedAt; std::optional<Ns> swapReturnedAt;
    PassCounts passes;
    std::optional<CaptureOutcome> capture;
};
using Deadline = std::chrono::steady_clock::time_point;
Result<Lease> tryAcquire();
Result<Lease> acquire(Deadline until);
Result<Ticket> publish(Lease lease, FramePacket packet);
void abandon(Lease lease) noexcept;
std::optional<Receipt> pollReceipt();
Status drainThrough(Ticket accepted, Deadline until);
void requestStop(StopReason why) noexcept;
Status join();
~~~

- Deadline 是绝对单调时间。tryAcquire 无槽返回 Busy，acquire 到期仍无槽返回 Timeout，关停优先返回 Closing。成功取得 Lease 时固定 ticket，预留当前代下一 publicationSeq。仅 GT 可有一个 Building。若处理输入改变了场景或表面代次，先 abandon 并在安全点重领，不能原地改票据。构造异常由 Lease 析构放弃。publish 和 abandon 按值接管 move-only 对象，调用方显式 std::move。失败归还槽与临时引用，无异步回执，GT 保留脏状态。
- single 以相同消费函数内联执行，完成回执也由 pollReceipt 取走。threaded 发布只确认成功接收。完成以所有权转移或锁保护，禁止轮询未同步的布尔值。GT 收取后释放槽。每个已接受帧恰好一个 End，按发布顺序收取。drainThrough 和 pollReceipt 共用一次性收取路径，捕获字节、计数和错误都必须转给同一个 GT 处理器。错误也要归还资源。
- drainThrough 只接受本运行期已发布的完整 Ticket。只等待该票及之前的 CPU 终态，绝不等待未来帧或把它当 GPU 栅栏。允许传当前未收票据或最后一次收取的票据，其他已归档/无效票据立即拒绝，禁止用 frameId 加减一推断。调用方在 GT，内部泵事件和消费回执，经统一处理器保留最后状态。超时保留未完成所有权。禁止 RT 等 GT 回调，禁止完成回执依赖新帧。requestStop 幂等、可唤醒，join 仅 GT，细则见 09。
- Swapped 表示当时有效的目标执行完成且交换调用返回，不能证明系统已显示。Captured 用于只捕获任务。正常帧附带截图仍返回 Swapped。尺寸失效不交换，end=SkippedSurface。替换场景或停止时未执行帧可 Cancelled，必须整代退役或关闭后才能放弃增量。

## C05　命令、资源与完成点

~~~cpp
Result<Commands> encode(const PreparedFrame& frame, const BackendCaps& caps);
Status validate(const Commands& commands, const RegistryView& resources);
Result<Handle> create(const ResourceDesc& desc, Frozen<Bytes> initial);
Result<Submission> execute(const Commands& commands, Target target);
Status retire(Handle handle, Completion lastUse);
bool isComplete(Completion point);
Result<Capture> readback(const CaptureRequest& request);
Status present(const Surface& surface, Ticket ticket);
~~~

CaptureOutcome 在 Receipt 前定义，含目标 ticket、读回状态、宽高、格式和仅移动的像素缓冲区。可选字段为空表示未请求。读回成功与最终写文件状态独立记录，详见 02 第 6 节。

PreparedFrame 绑定同一 ticket 的多视角结果、配置和冻结块。Commands 是有序值列表和自有字节块。禁止使用 void*、GLuint、回调、未保活的 span、驱动映射指针。只读视图在调用期间有效。资源创建、retire、execute、isComplete、readback、present 在唯一设备所有者上执行。GT 通过可靠控制消息请求资源，拿回句柄和状态。RegistryView 只读元数据。Submission 给出提交序号、所用页、资源租约和完成点，GL 信号须覆盖最后相关命令。GPU 使用顺序与 CPU 命令序一致。

| 记录 | 必填和验证 |
|---|---|
| Upload | 目标版本、偏移、字节数与块索引。无符号加法防溢出，不得越界。上传页未完成不复用 |
| BeginPass / EndPass | Pass ID、viewId、视口、附件、清除动作、按子资源读写声明。无嵌套，先写后读或读已初始化资源。禁止同一子资源无声明读写反馈 |
| Bind / Draw | 管线、几何、材质、常量切片、深度和混合策略、索引类型、偏移、数量、实例范围。0 实例不画，非法范围整表拒绝 |
| Resolve / Composite / UI | 显式源与目标、采样数和像素范围。UI 在合成之后。恢复状态，不能污染下一视图 |
| Capture / Present | 捕获绑定指定附件、阶段、目标帧和尺寸，独立返回字节。present 只在末尾一次。后台测试目标允许零次 |

命令粒度按 Pass/批次，复用现有 Binder 作为后端内部实现。校验先于首条有副作用的命令。空执行器只记录合法状态变化、资源引用和顺序，无 GL。驱动在执行中失败无法撤销已经发出的命令，标记 Failed，停发、隔离该目标并走受控退出。不得宣称 CPU 事务能回滚 GPU 指令。

**M5d 所有者闸门（过渡形态）**　`renderer/rhi/gl/GlOwnerGate.h` 由工程 `ForcedIncludeFiles` 强制包含进生产 TU（`glad.c` 豁免），把 106 个 `gl*` 入口宏化为 owner 校验转调：`bindGlOwnerThread()` 首绑后，非 owner 线程调用返回安全值且不触达 glad；查询 API `glOwnerGateAllowedCalls()/RejectedCalls()/LastRejectedFunction()/BindCount()/OwnerThreadHash()`。闸门保证 C05 第 5 条“错线程在进入 GL 前失败”对既有 B1–B3 调用立即生效，但这些调用尚未改写为 `Commands`；`GlExecutor` 仍只覆盖 T14 子集。详见 [M5d 记录](../acceptance/m5d-gl-owner-gate.md)。

## C06　控制面

~~~cpp
Status resize(Surface desired);
Result<StagedScene> stage(const SceneRequest& candidate);
Status activate(StagedScene ready, const Stamp& expected);
void abort(StagedScene ready) noexcept;
Result<UiPacket> freezeUi(const UiSource& input);
Status resolvePick(const PickEvent& event, const PickRecord& displayed);
~~~

这些是 GT 编排入口。resize 仅提交意图，等确认后放行。stage 可失败且不改在线世界。activate 消费一次性候选，先比较四字段与代次，再进入不可失败的交换段。abort 仅对未消费候选有效。UI 冻结与拾取按 09 执行。控制通道独立于帧槽，按序可确认，resize 可合并未处理请求。关闭、致命错误走独立停止标志，不需要队列空间。

**M6 UI 冻结与所有者绘制（同步形态，2026-12-24）**　`application/RuntimeUiPacket.h` 定义纯 CPU 的 `freezeUi(const UiSourceView&, const UiFreezeOptions&) -> UiFreezeResult` 与 `validateUiPacket(const UiPacket&) -> std::string`：把当前 ImGui 绘制列表深拷贝为顶点/索引/命令/裁剪/纹理引用，字体图集仅在摘要变化时随包携带（`knownFontDigest`）；不支持的回调、多视口、未知纹理与畸形输入在分配前拒绝。`RuntimeGuiHost::freezeFrame` 不触 GL；`RuntimeGuiHost::drawFrozen` 由 `renderer/rhi/gl/GlUiDraw` 以自己的程序/VBO/IBO 与字体 LRU（≤4）在所有者线程绘制，保存并恢复全部触及的 GL 状态，错线程在进入 ImGui/GL 前被拒（`wrong-thread`）。`renderFrame` 为同一线程先冻结后绘制的同步便捷入口；M6 不拆平台/设备线程，threaded 仍被 `--render-execution=` 校验拒绝，平台半分离与设备执行器调度随 M8。验证：T22 30 子断言、T24/write-fail 4 子断言；T02 首尾捕获均先于 swap。

## C07　状态与诊断

Result<T> 成功独占 T，失败含 code、stage、可选 ticket、资源键与短原因。Status 成功为 Ok。无失败值冒充空结果。

| 状态 | 责任与恢复 |
|---|---|
| Busy / Timeout | 未取得许可时继续泵事件，已发布任务保留所有权。检查点超时记失败 |
| StaleScene / SequenceGap | 拒绝错误代次或断链，停止该代后续绘制，重建全量 |
| StaleSurface / StalePick | 尺寸已变跳过交换。拾取过期不改选择与历史 |
| StaleCommit / CommittedWithWarning | 前者保留旧世界，后者保留新世界并隔离输入 |
| InvalidData / InvalidHandle / OutOfBudget | 在提交前拒绝并报告边界。已发布帧仍给终态 |
| WrongThread / Unsupported / DeviceError | 进入 GL 前拦截错误线程，预检拒绝能力缺失，执行期设备故障停发 |
| Closing / Cancelled / NeedsResync | 拒绝新帧，收齐旧任务。时间跳变按 10 的重建规则单独处理 |

同一状态可反复观测，资源和回执只消费一次。Result<T> 采用项目内标签结果（例如 std::variant<T, Error> 的封装，T 允许仅可移动），不得要求 C++23 的 std::expected。错误路径的 frameId、epoch、完成点都必须能在追踪中定位。

## C08　现有对象怎样过渡到句柄

1. 把模型解码、顶点与边界计算、纹理解码和材质参数收集移到不触发 GL 的描述构建层。资源键由资产身份、子资源、版本和布局构成。相同键共享一个冻结版本。运行时生成体也必须有稳定键。GT 不再通过构造 Geometry、Texture 或 InstancedMesh 隐式分配 GL 资源。
2. GT 以 requestId 和候选代次提交资源描述。设备所有者返回同键的 Ready(handle) 或 Failed(code)。未就绪时保留旧可用版本，首次加载未就绪不得伪装成空几何成功。被取消候选的迟到成功结果只送退役。控制消息优先于等待它的帧，禁止资源请求等待尚未发布的后续帧。
3. 旧 Binder 需要的后端对象可只在所有者内部由已上传资源构造或查找，不得回填 GT 的 Scene。命令材料参数按版本解析。调试覆盖、环境资源和共享纹理走相同寿命流程。GT 上保留的包围体、拾取和保存信息必须足以在无 GL 时使用。
4. M3–M4 同步影子比对阶段可用临时逻辑键表对应旧对象。M5 引入真实 Registry 后删除该旁路。M8 启用前检查加载、编辑新增、Undo 恢复、预览、失败预备和析构六条路径，任何路径仍可能在 GT 触发 GL，就保持该路径仅同步。

## C09　C++20 并发约束

以下为实现约定。C04 为执行器成员，队列状态随运行实例存在，不能复用进程全局停止源。

- **线程对象**　入口用 `std::jthread`，传入 `std::stop_token` 和有稳定地址的 ExchangeState。状态与锁先构造，线程成员最后声明。所有者启动后不可移动。仅 GT 操作线程对象和 join，其他路径只持有运行期的停止源副本或上报失败。每次启动创建新停止状态。入口捕获所有异常。当前执行中的帧若尚无终态则置 Failed，逐一取消尚未执行的余票，再通知 GT。完成过的票据不得重写。禁止异常越出线程入口。
- **等待条件**　一个 `std::mutex` 保护生命周期、槽位、序号、队列及控制状态。`std::condition_variable_any` 使用带 token 与谓词的 wait / wait_until。唤醒后在锁内按「致命错误 → 停止/取消 → 可执行工作 → 超时」重判。等待返回 true 仅代表谓词为真，可能同时已停止。GT 在创建 jthread 后立即用 get_stop_source() 取得停止源副本，启动握手前不向其他调用者公开执行器。线程入口直接使用 jthread 注入的 token，同一运行期内各副本共享这份停止状态。停止阶段改走专用收尾循环，不能用已停止 token 自旋等待清理确认。2 ms 是事件泵等待切片，调度器可能更晚唤醒。
- **停止顺序**　在锁内设置 Closing、保存首个失败原因，锁外 notify_all 并对共享停止源 request_stop。停止回调可能在请求方线程内同步执行，禁止带队列锁请求停止、注册或析构可能重入的回调。停止请求本身不代替 join，不能取消正在执行的驱动调用。不要用 `std::atomic::wait` 等待带截止时间的队列容量。
- **线性化点**　publish 在同一临界区校验 owner、槽次、完整票据、当前运行状态和包头并将 Building 改 Ready。该点之前失败只走同步错误。该点之后不论 single 或 threaded，publish 都返回已接受的票据，执行错误只通过一次终态返回。单线程也在解锁后消费。先后顺序按发布记录，后票即使先取消也不可越过前票收取。
- **所有权**　Lease 含槽号与每次领取递增的 slotVersion。移动构造必须使源无效。析构仅归还仍匹配且处于 Building 的槽。移动赋值须先放弃旧租约或直接禁用。Packet、Lease、StagedScene 和 ResourceLeases 都应静态断言不可复制、无抛移动构造。底层成员不满足要求时改为移动所有权指针。不得把已发布数据继续保存在调用方的引用、span 或 map 迭代器里。
- **锁外清理**　用锁只交换所有权和小型状态。包、命令、带自定义删除器的 shared_ptr 在锁外析构。资源最后引用的通知路径不能等待控制队列空位，不分配、不抛异常。按已登记的资源槽预留退役标记，所有者扫描或收取。GPU 使用权必须在 CPU 帧释放前移交到 Submission，失败分支由设备所有者保留至安全回收。
- **内存可见性**　所有者在发布前写完帧数据，解锁与消费端对同一互斥量加锁形成 happens-before；回执反向同理。唤醒只促使重新检查，不能替代同步。relaxed 原子计数仅作无依赖统计。无锁队列未列入一期。

验证时将“停止已请求且谓词同时为真”“notify 早于 wait”“移动源对象先析构”“关闭时控制队列已满”作为必测子例。见 [二次审查](12-second-review.md) 和 [C++20 探针](../examples/cpp20-probe.md)。

**M7 有界交接、票据预约与可取消消费（纯 CPU，2026-12-24）**　`engine/frame/FrameExchange.h/.cpp` 落成 C04/C09 的第一份实现（`GL_FRAME`）：2 槽、每槽 `Free→Building→Ready→Executing→Completed→Free`；`tryAcquire`/`acquire(deadline)` 返回 move-only `Lease` 并固定票据、**预留** `publicationSeq`；`abandon` 回滚未用预约；`beginSceneEpoch`/`beginSurfaceEpoch` 使旧代 Building 租约与 Ready 票据失效（旧票 `Cancelled`、旧租约 `publish` 得 `StaleEpoch`、新代序号重开、frameId 不复用）；`publish(Lease, FramePacket)` 返回已接受票据（`FramePacket` 仅移动，副本用 `cloneFramePacket`）。等待为单互斥量 + `condition_variable_any` 带 `stop_token` 谓词，唤醒顺序“致命错误 → 停止/取消 → 可执行工作 → 超时”；`requestStop` 锁内置 `Closing`、锁外 `notify_all` 并请求停止源；`pollReceipt`/`drainThrough` 共用一次性收取路径，只接受本运行期已接受票据；控制通道独立定容 3（满 `ControlFull`，停止后可排空）。Single 内联消费与 Threaded（`std::jthread`）共用同一状态机；消费者异常当前 `Failed`、余票 `Cancelled`、`acquire` `Closing`。无设备假执行器 `application/FrameTestExecutor.*` 以 `--verify-frame-pipeline=queue --frame-queue-case=T15|T16` 驱动 T15 六子断言与 T16 两子断言（种子 1337/2468 × 10000 票据 × single/threaded，`lastDelivered=Swapped-only`），`tools/queue_evidence.psm1` 校验 `FrameQueueSubcheck`/`FrameQueueStats`/`FrameCheck`。真实 RT 线程、GL 与窗口仍归 M8，`--render-execution=threaded` 仍 exit=2。详见 [M7 记录](../acceptance/m7-bounded-exchange.md)。

**M8 独立 RT 线程、设备握手与有界关闭（2026-12-24）**　`application/RuntimeFrameExecution.h/.cpp` 把 C04/C09 的 `FrameExchange` 接到真实 GL：`single` 在 GT 内联、`threaded` 在独立 RT 线程消费；RT `threadStart` 顺序 `glfwMakeContextCurrent → gladLoadGLLoader → bindGlOwnerThread → 设备初始化（FBO+RGBA8 纹理）→ 内容预备 → Ready`，`threadExit` 逆序 `释放 GL 资源 → glfwMakeContextCurrent(nullptr) → unbindGlOwnerThread`，GT 在 `join` 后以 `contextBoundAfterJoin=false`、`ownerBoundAfterJoin=false`、`gateAllowedAfterJoin` 不变、`glCallsAfterUnbind=0` 复核（T17 `shutdown-handshake`/`empty-queue-close` 等）。`GlOwnerGate` 增 `unbindGlOwnerThread()`（仅当前 owner 线程可解绑；生成器排除 8 个 gate helper 名后重生成，106 wrappers 不变），实现 GT→RT 的 owner 移交；`FrameExchange` 增 `ConsumerLifecycle`（`threadStart`/`threadExit`）、`ControlMessage::Kind::Resize=4`（`id`=surfaceEpoch、`detail`="<w>x<h>"）与 fatal 时 `failureDetail_` 回退 `slot.receipt.status`。消费者帧前应用 Resize（零尺寸→挂起 `zero-size-surface`、分配失败→保留旧 target `target-allocation-failed`、成功→新 FBO+纹理）；状态色 clear →（`blocks->capturePath` 非空时）`glReadPixels`→top-down→`writePpm(..., announce=false)`（失败不改 swap）→ `glfwSwapBuffers` → `Swapped` 回执；状态 `full` 接管、`delta` 仅接受 `applied`/`applied+1`，缺口 `Failed`/`needs-resync:state-gap` 不致命。`shutdown()` 幂等：Threaded `requestStop→join`、Single 内联 stop+release；失败启动走已做步骤的逆序清理。`--verify-frame-pipeline=runtime --frame-runtime-case=T17|T21 --render-execution=single|threaded`（threaded 仅 runtime 开放，其它模式 exit=2）由专用 harness 驱动，`tools/runtime_evidence.psm1` 校验 T17 7 子断言与 T21 4 子断言证据（T21 manifest 含 23 张 `out/rt-t21-*.ppm` 的 captures）。生产 `Application`/`RuntimeFrameRunner` 启动关闭链与编辑器主循环仍归 M9/M10。详见 [M8 记录](../acceptance/m8-runtime-thread.md)。

**M9 编辑器手势票据、冻结候选与事务代次（2026-12-25）**　在既有 C04–C06 上落成编辑器侧契约：`EditorInputRouter` 按下时对 `PickFrame` 做手势快照并分配 `gestureId`，按下/移动/抬起/取消/滚轮事件带同一票据；`takePendingEvents()` 交出取消/滚轮事件，`invalidatePickFrame()` 只取消 PendingClick/BoxDrag（同一数组 `Cancelled`），不吞其它事件。`tools/editor/FrozenPick.h` 定义无对象指针的冻结候选/命中（`FrozenPickCandidate`/`FrozenPickSet`/`FrozenPickHit`/`FrozenPickResult`）；`collectFrozenPickCandidates(scene, frame, hostOrder)` 按宿主 DFS 先序冻结，`pickNearestFrozen`/`pickBoxFrozen` 按按下几何解算（`Invalid` 优先于 `Miss`），`resolveFrozenKeysLive` 只在当前代回查（`degraded`/`old-generation`/`missing`）。`RuntimeDisplayHistory` 保存交付帧的不可变拾取记录与旧代拒绝；`RuntimeSceneHandoff` 承载预备/提交/回滚、旧代迟到回执拒绝、后置异常 `CommittedWithWarning` + 拾取隔离、首包按最终世界冻结与首 swap 门、预览代次（`PreviewToken`/正式时钟冻结/`F5` 取消与确认/9 跟随者）与 `stateRevision`/`savedTick` 一致性。T18 `editor/pick` 7 子断言、T19 `editor/reload` 7 子断言、T20 `editor/preview` 8 子断言由 `application/RuntimeEditorPickVerification` 与 `RuntimeEditorTransactionVerification` 驱动（`--verify-frame-pipeline=editor --frame-editor-case=T18|T19|T20 --render-execution=single|threaded`），`tools/editor_evidence.psm1` 校验 `FrameEditorSubcheck`/`FrameEditorStats`/`FrameCheck`。`FrameExchange` 消费者等待改普通谓词（`fatal_`/`closing_`/`token.stop_requested()`/就绪工作）消除 libstdc++ `stop_callback` 死锁。生产 `Application`/`RuntimeEditorLifecycle` 主循环与 `both` 执行方式仍未切换（归 M10）。详见 [M9 记录](../acceptance/m9-editor-transactions.md)。

**M10 验收驱动与比较器契约（2026-12-25）**　`tools/verify_frame_pipeline.ps1` 的 `-Execution both` 只对 `runtime`/`editor` 各执行 single+threaded 两次，结果标签带执行后缀（`T17/single`、`T17/threaded` 等），其它模式仅 single；显式 `-Execution threaded` 仍仅 runtime/editor，其它模式 exit=2。`tools/compare_frame_runs.ps1` 消费 `frame-paired-acceptance/v1` bundle（身份/快照散列、36 轮=3 负载×{A-B,B-C}×6 轮、采样/追踪一致、截图/耐久/资源/重叠证据），输出 `Promoted`/`NotPromoted`/`Invalid`（exit 0/1/2；`-AsJson` 结构化结果，`-OutJson`/`-OutReport`、`-RequireFiles` 强制证据落盘、`-Help`）；拒绝缺轮次、重复/乱序轮次、程序散列不符、effective/采样/执行政策不符、旧截图、样本不足、资源超限、耐久不合格与算术不一致。**合成负样本自测（61 用例/121 checks）不构成 T23 证据**；T23 性能结论未测，默认执行方式保持 `single`（D19）。

## T23 原生计时记录（2026-12-26）

[T23 原生复验](../acceptance/t23-native-20261226.md) 保留原 v1 格式与拒绝规则。独立诊断构建使用 MSBuild 属性 `T23Probe=true`。正式二进制不编入工具代码。每个进程的 run.json 记录程序散列、启动参数、尺寸变化、起止时间和退出码。T23Input 以 seq 验证输入帧号，用 callback、sampled 和同帧 PresentedFrame.swapNs 计算两个延迟，均使用单调纳秒。T23Wait 记录有限等待次数与单次峰值。T23Region 按分配来源记录峰值、退出前存活和累计请求量。T23Upload 记录单帧缓冲区上传量及调用数的各自峰值。t23-gpu.csv 的 issued 行给出发出查询的帧及数量，result 行记录读取帧、来源帧、通道编号和耗时。独立输入与 GPU 诊断不能代填主测行。不得使用第 721 帧图像冒充第 720 帧。

## 2026-12-27　生产帧调度和拾取提交

- `RuntimeFrameCallbacks::freezeDisplay(ticket)` 由 GT 在发布前固定窗口、相机、文档和投影版本，完成拾取边界预热。返回的 `RuntimeDisplayWork` 含 build 和 commit。仅 build 短暂引用活世界。GT 在单线程内联绘制之前或双线程发布之后运行 build，必须早于任何下一次世界修改或事件泵。RT 不访问工作对象或索引。
- `Pending` 仅归 GT，按票号保存 commit 和索引时间。回执必须匹配队首、物理槽与当前窗口版本。跳过、失败和旧表面的帧不能发布拾取结果。`PresentedFrame.indexNs` 是同一票号下 GT 的建表区间，未建表为 0,0。只与同票 RT 场景比较。跨帧重叠继续按相邻票号的 worldNs 与 sceneNs 严格相交判断。
- `FramePacer` 只交换时间量和序号，预测不授予帧槽。RT 通过互斥量发布节拍和服务耗时，GT 不持锁等待。正常路径无需等待刚提交帧的交换确认。缺槽只等最早在途帧，换景、退出等仍按原边界排空。
- 阴影缓存使用冻结网格的来源标识。几何或材质替换时更新标识，材质遮罩、实例和变换仍独立检查。文档内程序几何按几何编号和着色器布局复用。阴影流使用独立 VAO，保留相机通道实例数据。
- [PROD-16 输入延迟复验](../acceptance/prod16-latency-20261227.md) 记录脚本投递、独立到达和系统唤醒时间的不同口径。

## 2026-12-27　PROD-17　资源保护与退出协议

- `FrameStorage::Scope` 只在 GT 冻结 UI、代理树及提取数据时关联实际帧槽。单线程 1 槽、双线程 2 槽，每槽 16 MiB。可跨线程归还，分配前先与剩余额度比较。C++ 分配器元数据、直接 malloc、拾取历史、静态资源与驱动副本独立核算。拒绝时不发布、保留脏标记，重用取模槽前排空旧回执。
- `GlUploadPages::Frame` 由 GL 所有者取得一页，容量 16 MiB，最多三页。GT 预检实例与 UI 的已知总量。RT 产生的动态数据在每次 GL 复制前校验剩余量，迟到的越界禁止截图和交换并关闭会话。换景前在所有者线程等待退役，超时不进入新代次。独立 GL 完成点不由 CPU 回执替代。
- `RuntimeVerificationCapture::Reservation` 校验乘法和 32 MiB 上限，只允许一个 RGB8 读回，范围退出释放。控制通道默认和硬上限为 32，邻接 Resize 只保留最新值，可靠消息形成顺序边界，未接受返回 ControlFull。候选准备与 F5 共享一个位置，冲突返回 Busy。
- `serviceOwner` 只在负载存活期间借用指针。等待按 1 ms 检查平台事件。发生致命错误时停止接收、取消未执行帧并清算，已开始执行的调用返回前不能释放栈或上下文。5 秒告警和 30 秒无进展超时由外部测试监督。
- `ResourceSummary` 的 cpuPeak 为单槽最高请求字节，uploadPeak 为单页最高写入字节，pagesPeak 为峰值页数，pageWaitNs 为满页等待总纳秒，retiringPeak 为排空时持有完成标记的页数峰值。验收要求 cpuLive、pagesLive、retiring、captureLive、pending 为零，同时检查 ProductionSummary 与实际交换数。
