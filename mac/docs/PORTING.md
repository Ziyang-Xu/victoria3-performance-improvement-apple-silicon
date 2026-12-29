# 移植进度：与 Windows 版逐项对照

对照对象是上游 `v0.5.1`（清单见 [ARCHITECTURE.md](../../docs/ARCHITECTURE.md) 第 2 节），已合并到 PR #16。**Mac 版没有复现全部功能。** 它保证的是模拟结果与未打补丁的游戏一致，不是功能与 Windows 版相同。

**范围**：只针对无 Mod 的原版和只开 Victorian Century 的游戏，其他 Mod 组合不测试。联机功能不移植，联机时补丁自动走原版。

## 对照表

状态含义：**已覆盖** = 同一处浪费已消除；**部分** = 目标相同，但只做了一部分；**待做** = 有数据支持；**待测** = 还没有在 Mac 上测过占比；**不做** = 理由见备注。

| 上游功能 | 状态 | Mac 版的做法或依据 |
|---|---|---|
| 造船队列 | 已覆盖 | `ship_queue`，另外按商品合并累加 |
| `migration_direct_lookup` | 已覆盖 | `migration_lookup` |
| `copy_slots` | 已覆盖 | `migration_lookup` 不再复制整表，无需复用复制缓冲 |
| `smart_pace` | 部分 | `pace`：无键鼠输入 1.5 秒后把插队渲染的间隔放宽到 50 ms。缺游戏速度与暂停判断、开局宽限期、事件唤醒 |
| `queue_eval_fast`、`invest_priority_fast` | 部分 | `invest`：缓存评分期间 4 个与候选建筑无关的查询。没有队列索引，也没有并行预计算 |
| `pop_set_fast` | 已覆盖 | `pop_set`：用 NEON 一次比较 16 个元素。上游维护影子索引，要加锁并处理读档失效；这里没有额外状态 |
| `migration_commit_fast` | 部分 | 计算阶段：`migration_sort` 每州只评分一次，`migration_scan` 每个文化只筛选一次人口。提交阶段（`DoMigration`）约 1.6%，尚未处理 |
| `cnpm_fast` | 已覆盖 | `movement_predict`。上游用多线程算出精确支持率；调用处只拿它和门槛比较，所以这里按影响从大到小计算，上下界能定结论就停，单线程即可 |
| `invest_eval_fast` | 待测 | 合并投资估价里的商品循环，与 `invest` 是同一个热点 |
| `multicore_boost` | 待测 | 可借鉴的是细分 `UpdateStateTrades` 三批任务，以及 `UpdateAI` 从长到短派发。线程池配额部分依赖 Windows 优先级 |
| `stream_save` | 待测 | 边压缩边释放存档分段，降低存档时的内存峰值 |
| `low_mem_gfx` | 不做 | Mac 版默认就开着纹理流式加载，见下文“内存” |
| `gui_update_skip`、`military_gui_cache` | 待测 | 界面类，需要看主线程 |
| `map_diorama_opt`、`marker_diff_fast` | 待测 | 地图类，需要看主线程 |
| `compact_save` | 待测 | 需要单独测自动存档耗时 |
| `adaptive_pace`、`wait`、`yield_fast_skip` | 待测 | 调度类 |
| `state_trades_fast`、`market_delta_fast`、`goods_price_fast` | 待测 | 经济类 |
| `fast_isqrt` | 待测 | 定点数开方 |
| `astar_fast`、`supply_astar_fast` | 暂缓 | 1897 年 2 月窗口约占 1%。战争期可能更高，测过战争存档再定 |
| `modifiers` | 暂缓 | 约 0.5% |
| `pop_qual_fast`、`employment_commit_fast` | 暂缓 | 约 0.12% |
| `diplomacy_fast` | 暂缓 | 低于 0.4% |
| `pricing_grain`、`market_grain`、`construction_grain` | 暂缓 | 试过把所有并行循环统一调细，没有收益。没有逐项试过 |
| `release_short_label` | 不做 | 省的是 MSVC 短字符串的堆分配。标签长 19 字节，libc++ 可以就地存放 |
| 进房重建、编队区域排序、`oos_checksum_fast`、`infra_sync_fix` | 不做 | 联机功能 |
| `V3Scheduler.dll` | 不做 | 依赖 Windows CPU Sets 和 EcoQoS |
| `V3Memory.dll` | 不做 | 同样的 mimalloc 选项在 Mac 上不省内存，见下文“内存” |
| 投资计时诊断（PR #16） | 不做 | Windows 诊断工具，Mac 用 `sample` 和 `V3PERF_SPLIT` |

表中占比来自一份 1897 年的 8 Mod 存档。当前两个场景的分布不同（`pace` 开启，占模拟线程的墙钟时间）：

| 项目 | 原版 1841 | VC 1878 |
|---|---:|---:|
| 等渲染线程归还世界锁（tick 内 + tick 之间） | 9.9% + 6.5% | 约 11% + 1.2% |
| 自治投资 | 1.2% | 8.4%（其中排队后重新校验队列 2.2%） |
| 创建新政治运动 | 低于 0.6% | 8.3%（`movement_predict` 之前） |
| 移民计算与提交 | 0.6% | 8.2%（`migration_scan` 之前） |
| `UpdateAI` | 4.9% | 8.2% |
| 修正器 | 4.9% | 1.4% |
| 人口增长 | 3.0% | 2.5% |

**Mac 版独有**：`goods`（商品读取）、`profession_cap`（职业人数上限）、`unit_number`（部队编号）。它们是在 Mac 上采样发现的热点。

## 等渲染锁的机制

`pace` 开启后，模拟线程仍要等渲染线程归还世界锁：原版 1841 约 16%，VC 1878 约 12%。

- 渲染线程每帧只在 `CIngameInterfaceIdlerGfx::UpdateOneFrame` 开头的一次虚调用（`0x102540cfc`）期间持锁，也就是界面逻辑更新。提交绘制和等待显示都在放锁之后。
- 模拟线程在 `CRenderFrameIfNeeded` 的构造里放锁，在析构里重新取锁（`CScopedGameStateRelease`），等的就是这段界面更新。
- 所以有两种减法：拉长间隔（`adaptive_pace`，只影响 tick 内的部分，会降低无操作时的帧率），或缩短每帧持锁时间（`gui_update_skip`，两部分都受益，帧率不变）。先做后者。它只针对界面控件遍历，约占持锁时间的三分之一，预计省下的不会超过等待时间的三分之一。
- 上游发现开局第 1 天就降帧会让异步界面命令落到不同的 tick，因此加了 4 天宽限期。Mac 版的 `pace` 没有宽限期，三个测试窗口都从读档第 1 天开启，最终存档仍与原版一致。做 `gui_update_skip` 时要重新验证这一点。

## 内存

无 Mod 的 1836 年新开局跑 28 天，占用约 12 GB：游戏的堆 7.3 GB，图形 4.6 GB。数据见 [MEASUREMENTS.md](MEASUREMENTS.md#内存)。

- `footprint` 和 `vmmap` 里不带 “(graphics)” 的 `IOAccelerator` 是 **mimalloc 堆**（它把区域标记为 100 号，系统显示成这个名字），不是显存。
- 上游的 mimalloc 参数能被 Mac 版识别，但占用不变。分配器自己统计的提交峰值是 6.9 GiB，与堆的大小基本相同，可归还的空闲块很少。
- 纹理流式加载默认开启，关掉会多用约 0.3 GB，缩小缓存没有作用。

所以内存没有不改游戏数据就能调的开关，后续只处理 CPU 时间和存档峰值。

## 顺序

先测再做。每一步都要有前后数据，没有收益就不进默认配置，并把结论写回上表。

1. **`gui_update_skip`**：缩短每帧持锁时间，见上文。原版早期最大的一块就是等锁，两个场景都受益。做完再看 `adaptive_pace` 是否还有必要。
2. **自治投资**：`invest_eval_fast` 的商品循环，以及每次排队后重新校验整个队列（`FirstQueueValidationPass`）。
3. **后期原版**：继续推进无 Mod 存档到 1880 年前后，补一个后期场景再采样。
4. **`UpdateAI`**：VC 1878 里集中在部署军队的补给预测与寻路，对应 `supply_astar_fast`。
5. **移民提交**（`DoMigration`）、**人口增长与合并**。
6. **自动存档**：测 `compact_save`、`stream_save` 对应的耗时和内存峰值。
7. **节流补全**：游戏速度与暂停判断、`wait`。经济类和地图类随采样结果决定。

## 每项的完成标准

1. 反汇编确认同样的低效在 Mac 版里存在，并记录占比。
2. 纯逻辑部分有离线测试。
3. 游戏内影子校验零偏差，原版和 Victorian Century 两个场景都要跑。
4. 关闭影子校验再跑，最终存档与原版一致（忽略项见 `compare_runs.py` 的 `without_clock`）。
5. 单项收益用 `V3PERF_SPLIT=1` 在同一局里对照计时，整局比较看指令数；整体收益每批测一次，与原版交替各至少 3 次。数据记入 [MEASUREMENTS.md](MEASUREMENTS.md)。
