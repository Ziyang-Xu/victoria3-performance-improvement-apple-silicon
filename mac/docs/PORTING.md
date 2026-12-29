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
| `smart_pace` | 已覆盖 | `pace` 管 tick 之内，`frame_pace` 管整个主循环：最高速、未暂停、无键鼠输入时约 20 帧/秒，tick 结束即唤醒主循环，读档后 4 天内不启用。上游跳过画面时没有补动画时间，这里补了。模拟线程的 1 ms 轮询睡眠尚未改成事件唤醒 |
| `queue_eval_fast`、`invest_priority_fast` | 部分 | `queue_valid`：入队后校验队列时维护有效订单数。`invest`：缓存评分期间 4 个与候选建筑无关的查询。没有并行预计算 |
| `pop_set_fast` | 已覆盖 | `pop_set`：用 NEON 一次比较 16 个元素。上游维护影子索引，要加锁并处理读档失效；这里没有额外状态 |
| `migration_commit_fast` | 部分 | 计算阶段：`migration_sort` 每州只评分一次，`migration_scan` 每个文化只筛选一次人口。提交阶段（`DoMigration`）约 1.6%，尚未处理 |
| `cnpm_fast` | 已覆盖 | `movement_predict`。上游用多线程算出精确支持率；调用处只拿它和门槛比较，所以这里按影响从大到小计算，上下界能定结论就停，单线程即可 |
| `invest_eval_fast` | 待测 | 合并投资估价里的商品循环，与 `invest` 是同一个热点 |
| `multicore_boost` | 待测 | 可借鉴的是细分 `UpdateStateTrades` 三批任务，以及 `UpdateAI` 从长到短派发。线程池配额部分依赖 Windows 优先级 |
| `stream_save` | 待测 | 边压缩边释放存档分段，降低存档时的内存峰值 |
| `low_mem_gfx` | 不做 | Mac 版默认就开着纹理流式加载，见下文“内存” |
| `gui_update_skip` | 已覆盖 | `gui_pace`：无操作时控件数值每 200 ms 刷新一次。上游按 4 个 tick 计，这里按时间计，与游戏快慢无关 |
| `military_gui_cache` | 暂缓 | `frame_pace` 之后界面更新只占很小一部分 |
| `map_diorama_opt`、`marker_diff_fast` | 待测 | 地图类，需要看主线程 |
| `compact_save` | 待测 | 需要单独测自动存档耗时 |
| `adaptive_pace` | 暂缓 | 在重 tick 里把画面间隔拉到 150 ms。限帧后 tick 内等锁只剩约 6%，再拉长会明显卡顿 |
| `wait` | 已覆盖 | `yield`。上游改成短自旋；Mac 上的问题不同，是 `sched_yield` 会压低调用者的优先级，换一种让出方式即可。收益小，主要是减少停顿 |
| `yield_fast_skip` | 待测 | 调度类 |
| `state_trades_fast`、`market_delta_fast`、`goods_price_fast` | 待测 | 经济类 |
| `fast_isqrt` | 待测 | 定点数开方 |
| `supply_astar_fast` | 已覆盖 | `path_reach`。上游在一轮 `UpdateAI` 内缓存路线和通行权。1880 年的原版里 93% 的搜索以“走不通”告终，而同一目标内重复的只有 28%，所以改为从目的地反向判断，不需要缓存 |
| `astar_fast` | 暂缓 | 单一海路或陆路的搜索（`FindPathImpl`），1880 年的原版里约占模拟线程 1.4% |
| `modifiers` | 暂缓 | 约 0.5% |
| `pop_qual_fast`、`employment_commit_fast` | 暂缓 | 约 0.12% |
| `diplomacy_fast` | 暂缓 | 低于 0.4% |
| `pricing_grain`、`market_grain`、`construction_grain` | 暂缓 | 试过把所有并行循环统一调细，没有收益。没有逐项试过 |
| `release_short_label` | 不做 | 省的是 MSVC 短字符串的堆分配。标签长 19 字节，libc++ 可以就地存放 |
| 进房重建、编队区域排序、`oos_checksum_fast`、`infra_sync_fix` | 不做 | 联机功能 |
| `V3Scheduler.dll` | 不做 | 依赖 Windows CPU Sets 和 EcoQoS |
| `V3Memory.dll` | 不做 | 同样的 mimalloc 选项在 Mac 上不省内存，见下文“内存” |
| 投资计时诊断（PR #16） | 不做 | Windows 诊断工具，Mac 用 `sample` 和 `V3PERF_SPLIT` |

表中占比来自一份 1897 年的 8 Mod 存档。当前两个场景的分布不同（只有 `pace` 节流、尚无 `frame_pace` 时采样，占模拟线程的墙钟时间）：

| 项目 | 原版 1841 | VC 1878 |
|---|---:|---:|
| 等渲染线程归还世界锁 | 9.9% | 约 11% |
| tick 之间睡眠，等主循环发出下一个 tick | 6.5% | 1.2% |
| 进入各数据库（`db_access` 之前） | 3.3% | 5.8% |
| 自治投资 | 1.2% | 8.4%（其中排队后重新校验队列 2.2%，`queue_valid` 之前） |
| 创建新政治运动 | 低于 0.6% | 8.3%（`movement_predict` 之前） |
| 移民计算与提交 | 0.6% | 8.2%（`migration_scan` 之前） |
| `UpdateAI` | 4.9% | 8.2% |
| 修正器 | 4.9% | 1.4% |
| 人口增长 | 3.0% | 2.5% |

**Mac 版独有**：`goods`（商品读取）、`db_access`（数据库读取）、`ship_usage`（顶栏造船用量）、`profession_cap`（职业人数上限）、`unit_number`（部队编号）。它们是在 Mac 上采样发现的热点。

## 画面与模拟的相互等待

原版的画面和模拟在两处互相拖累，两处都与存档大小无关，所以早期存档受影响最大。

**tick 要等画面。** 下一个 tick 的命令由主循环发出（`CIngameIdlerLogic::PostPartialDailyTickCommand`），主循环每圈先走逻辑、再画一帧。画一帧要 12 ms 以上，主要在等显示器刷新和上一帧的渲染任务。因此 10 ms 就能算完的 tick 也要排到下一帧，相邻 tick 的间隔集中在帧周期的 1 倍和 2 倍（约 12 ms 和 25 ms）。

**模拟要等界面。** 画面开头的界面更新（`0x102540cfc` 处的虚调用）全程持有世界锁。模拟线程在 `CRenderFrameIfNeeded` 里定期让出这把锁，再等它还回来。`pace` 开启时，这段等待仍占原版 1841 约 10%。

对应的做法：

- `frame_pace`：无操作且以最高速运行时，画面限到约 20 帧/秒，中间各圈只走逻辑。主循环在 tick 结束时被唤醒，立即发出下一个。
- `gui_pace`：缩短每帧持锁的时间。`frame_pace` 之后帧数已经很少，它单独的收益变小。
- `ship_usage`：去掉界面里最贵的一个数字。它对有人操作时同样有效，前两项则不是。

验证要点：

- **必须只跳过画面，不能让主循环整体等待。** 第一版在画面函数开头睡满 50 ms，结果每个 tick 都变成 50 ms，等锁时间虽然下降，模拟反而变慢。只看等锁时间会误判，要看相邻 tick 的间隔。
- 自动存档由 tick 命令自己发出（`InternalExecute` 末尾），不依赖画面。
- 界面数据包装对象的清理（`PurgeWrappers`）由游戏状态计数器触发，不按帧数计，少画几帧不会误删。
- 上游发现开局第 1 天就降帧会让异步界面命令落到不同的 tick，因此保留读档后 4 天的宽限期。

## 走不通的补给路线

AI 评估登陆时，要为每支军队算一条到目标战区的补给路线。原版从出发州做 A* 搜索，走不通时要把能到的地方全部走完才返回，每次约 1.4 毫秒。目的地通常是敌国或没有通行权的国家：进入它的每条连接都不允许使用，所以从终点反向看，平均 1.1 个地点就能下结论。

- 判断沿用原版的两条规则：陆路连接只在起点所在区域、终点所在区域或跨区域连接上考虑；其余由寻路器的 `IsConnectionValid` 决定。
- 只提前返回“走不通”。反向走到起点或超过 64 个地点时，仍交给原版搜索，因此不影响路线本身。
- 反向搜索要求每条连接在两端都有登记。路网来自地图定义，每个路网核对一次，不满足就停用。原版地图共 223,384 个连接端点，全部成对。
- `UpdateAI` 先并行执行只读的 `CAIGoal::CheckForWantedCommands`，再串行执行收集到的命令。以后要在目标之内缓存别的结果，可以依靠这个边界。

## 内存

无 Mod 的 1836 年新开局跑 28 天，占用约 12 GB：游戏的堆 7.3 GB，图形 4.6 GB。数据见 [MEASUREMENTS.md](MEASUREMENTS.md#内存)。

- `footprint` 和 `vmmap` 里不带 “(graphics)” 的 `IOAccelerator` 是 **mimalloc 堆**（它把区域标记为 100 号，系统显示成这个名字），不是显存。
- 上游的 mimalloc 参数能被 Mac 版识别，但占用不变。分配器自己统计的提交峰值是 6.9 GiB，与堆的大小基本相同，可归还的空闲块很少。
- 纹理流式加载默认开启，关掉会多用约 0.3 GB，缩小缓存没有作用。

所以内存没有不改游戏数据就能调的开关，后续只处理 CPU 时间和存档峰值。

## 顺序

先测再做。每一步都要有前后数据，没有收益就不进默认配置，并把结论写回上表。

1. **后期原版**：1880 年的场景已建好并[测过](MEASUREMENTS.md#后期原版1880-年)，下一步按采样结果选热点。
2. **模拟线程的轮询睡眠**：处理完命令后固定睡 1 ms 再看有没有新命令，改成事件唤醒。
3. **有操作时的节拍**：移动地图时画面仍是满帧，tick 照旧要等画面。不能在画面中途直接补发 tick：发送条件里的标志位（`CIngameIdlerLogic+0x102`）在发出时置位，要等主线程的逻辑步处理完上一个 tick 的收尾命令才清除，而逻辑步会改动界面对象。只能在两帧之间多走逻辑步，代价是操作时帧率下降，优先级低。
4. **`UpdateAI`**：走不通的补给路线已由 `path_reach` 处理。剩下的是能走通的搜索和 `FindPathImpl`，两者都不大。另一项是收尾命令后的重算（`RunCounterBasedUpdates`），1880 年的原版里占模拟线程 12%，其中逐国更新合法性是串行的。
5. **移民提交**（`DoMigration`）、**人口增长与合并**。
6. **自动存档**：测 `compact_save`、`stream_save` 对应的耗时和内存峰值。
7. **自治投资的商品循环**（`invest_eval_fast`）。`db_access` 之后先重新采样，再决定是否还值得做。
8. 经济类和地图类随采样结果决定。

## 每项的完成标准

1. 反汇编确认同样的低效在 Mac 版里存在，并记录占比。
2. 纯逻辑部分有离线测试。
3. 游戏内影子校验零偏差，原版和 Victorian Century 两个场景都要跑。
4. 关闭影子校验再跑，最终存档与原版一致（忽略项见 `compare_runs.py` 的 `without_clock`）。
5. 单项收益用 `V3PERF_SPLIT=1` 在同一局里对照计时，整局比较看指令数；整体收益每批测一次，与原版交替各至少 3 次。数据记入 [MEASUREMENTS.md](MEASUREMENTS.md)。
