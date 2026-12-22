# 数值夹具与记录格式

[项目设计书](../README.md) · [验收规程](../docs/06-verification.md) · [开工预检](../acceptance/README.md)

- [vectors.json](vectors.json) 给出输入与预期。时间组相互独立，Tick 使用就近取整。队列与代理组按数组顺序执行。队列向量中的 publish 若未显式给出 acquire，表示先领取同号 Building 租约再发布。tryAcquire 无票据且返回 Busy 时必须保持状态原样。预期结果是未来测试的断言，不能把它们直接填作实测输出。
- [cpp20-probe.md](cpp20-probe.md) 提供可独立编译的标准库反例，验证并发语义，不需 OpenGL。
- [trace.csv](trace.csv) 是虚构的两个 CPU 帧和一个迟到查询。单位 ns。同一时基只对 CPU 列相减。41 的 GPU 耗时到 44 才回读，关联键仍是 41。空值表示不可得。显示事件不使用 swapReturn 推算。
- [report-template.md](report-template.md) 复制到验收目录并替换字段。执行驱动需同时导出原始分轮数据和时序，摘要不要代替日志。未执行项目不可写成通过。

模式覆盖键在 [06](../docs/06-verification.md) 中唯一维护。对照用例不依赖太阳系资产。记录种子、源文件和可执行文件散列。不要将真实用户场景、路径中的凭据或缓存日志提交到 Git。
