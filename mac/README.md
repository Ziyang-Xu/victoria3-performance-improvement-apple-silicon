# Victoria 3 性能补丁 · Apple Silicon

《维多利亚 3》Steam macOS 版 `1.15.3`（build 27028128，arm64）的原生移植。**没有复现 Windows 版的全部功能**，保证的是模拟结果与未打补丁的游戏一致。只在无 Mod 的原版和只开 Victorian Century 的游戏上测试。

- [FEASIBILITY.md](docs/FEASIBILITY.md)：可行性分析与风险
- [PORTING.md](docs/PORTING.md)：与 Windows 版逐项对照、后续顺序
- [MEASUREMENTS.md](docs/MEASUREMENTS.md)：实测数据
- [SIM_CANDIDATES.md](docs/SIM_CANDIDATES.md)：模拟线程热点的反汇编分析

## 使用

```sh
xcode-select --install          # 只需一次，提供编译器
mac/build.sh                    # 编译到 dist-mac/，并运行离线测试
python3 mac/scripts/play.py --check   # 检查补丁与游戏版本
python3 mac/scripts/play.py     # 带补丁启动游戏（Steam 需已登录）
```

不修改游戏文件，也不改存档格式。直接从 Steam 启动就是原版。Mod 组合沿用官方启动器上次选择的那一套，要更换请先在官方启动器里选好。日志在 `.local/play.log`，出现 `active features=…` 表示已生效。游戏更新后版本不符，启动器会拒绝启动；补丁自身也会再核对一次并停用。

## 功能

| 名称 | 作用 | 是否影响模拟结果 |
|---|---|---|
| `ship_queue` | 造船队列判重由 O(n²) 改为 O(n)，同一次刷新内复用计划，并按商品合并累加 | 否，与原版逐项比对 |
| `invest` | 自治投资评分期间，与候选建筑无关的四个查询每轮只算一次 | 否，与原版逐项比对 |
| `goods` | 读取商品数量时直接看位图，不再每次查询商品数据库 | 否，与原版逐项比对 |
| `migration_lookup` | 移民计算查一个文化的数值时，不再复制整张表 | 否，与原版逐项比对 |
| `profession_cap` | 缓存职业人数上限的对数计算 | 否，与原版逐项比对 |
| `pop_set` | 从利益集团和政治运动里移除人口时，用向量指令查找，不再逐个比较 | 否，与原版逐项比对 |
| `migration_sort` | 移民目标州排序时，每个州只评分一次 | 否，与原版逐项比对 |
| `migration_scan` | 给每个目标州挑选移民时，不再每次从头检查全州人口，每个文化只筛选一次 | 否，与原版逐项比对 |
| `movement_predict` | 判断新政治运动的支持率是否达标时，从影响最大的人口算起，结论已定就停 | 否，与原版逐项比对 |
| `queue_valid` | 每次下单后重新校验建造队列时，边校验边维护“每州每种建筑的有效订单数”，不再逐单重数 | 否，与原版逐项比对 |
| `db_access` | 读取商品、人口类型、建筑等 16 个数据库时，只查一次当前事务层，不再查四次 | 否，返回同一个地址，与原版逐项比对 |
| `ship_usage` | 顶栏“造船用量”刷新时，全国舰船只统计一次，不再为队列里的每支运输船队重数一遍 | 否，只影响显示，与原版逐项比对 |
| `path_reach` | AI 评估登陆和部署要查补给路线，多数目的地根本去不了。先从目的地反向看几步，断定走不通就不再搜遍全图 | 否，只提前得出同样的“走不通”，与原版逐项比对 |
| `unit_number` | 新部队编号由排序查找改为线性查找 | 否，与原版逐项比对 |
| `pace` | 1.5 秒无键鼠输入时，把 tick 内让渲染插队的间隔由 1 ms 放宽到 50 ms；有输入立即恢复 | 否，只改变出帧时机 |
| `frame_pace` | 无操作且以最高速运行时，画面限到约 20 帧/秒；主循环照常运行，上一个 tick 一结束就发出下一个，不再等显示器刷新 | 否，只改变出帧时机 |
| `gui_pace` | 同样条件下，界面控件的文字和数值最多每 200 ms 刷新一次；动画、提示框、地图标记不受影响 | 否，只影响显示 |
| `yield` | 等待并行任务时改用不降低优先级的让出方式，避免主线程偶尔停住几毫秒 | 否，只改变等待时长 |
| `diag` | 按 tick 任务统计墙钟与等待时间，并统计等世界锁的时间，默认关闭 | 否 |

`frame_pace` 和 `gui_pace` 依赖 `pace` 判断有没有人在操作，关掉 `pace` 它们也不起作用。读档后的前 4 个游戏日不启用。一动键鼠，30 ms 内恢复原版的帧率和刷新。

联机时以上功能自动走原版。联机优化不在移植范围内。

| 环境变量 | 含义 |
|---|---|
| `V3PERF_OFF=pace,ship_queue` 或 `all` | 关闭指定功能或全部优化，不影响 `diag` 等测试开关 |
| `V3PERF_PACE_MS=0..100` | 无操作时的间隔，`0` 关闭，默认 50 |
| `V3PERF_GUI_MS=0..1000` | 无操作时界面数值的刷新间隔，`0` 关闭，默认 200 |
| `V3PERF_PACE_ALWAYS=1` | 测速用：忽略键鼠输入 |
| `V3PERF_SHADOW=N` | 每 N 次调用让原版同时计算并比对，日志中 `mismatched` 必须为 0 |
| `V3PERF_SPLIT=1` | 同一局里让原版与新代码轮流处理调用，分别计时（支持 `pop_set`、`migration_sort`、`migration_scan`、`movement_predict`、`queue_valid`、`ship_usage`、`yield`）；`db_access` 改为启动后测一次单次调用的耗时 |
| `V3PERF_DIAG=1` | 启用 `diag` |
| `V3PERF_TEST_PORTRAIT=10:人物,人物…` | 测试用：从第 10 个 tick 起，每个 tick 替界面发一条肖像命令，人物填存档 `character_manager` 里的编号 |

## 测试

```sh
python3 mac/scripts/bench.py 名称 --save 存档.v3 --days 59 --dylib dist-mac/libv3perf.dylib --env V3PERF_PACE_ALWAYS=1
python3 mac/scripts/compare_runs.py 运行目录A 运行目录B
python3 mac/scripts/ab.py 场景 --rounds 3 native old:V3PERF_OFF=pop_set new:V3PERF_PACE_ALWAYS=1
```

`bench.py` 在 `.local/runs/` 里建独立用户目录，不读写真实存档。`compare_runs.py` 比较两次运行的最终存档，只忽略每次运行都会变的值：保存时的真实时间、文件头校验值，以及海战记录文字里的提示框流水号和内存地址。`ab.py` 交替运行多个配置，每次都把最终存档与原版比对，并把结果追加到 `.local/ab.jsonl`；场景写在 `.local/scenes.json`，格式见脚本开头。

- **影子校验不能代替存档比较**。每次调用都比对时（`V3PERF_SHADOW=1`），留在游戏里的是原版结果，存档必然一致。还要在不开影子校验时再跑一次，才能证明新代码单独运行也一致。
- **新开局不能用来比对存档**。每次新开局的随机种子不同，两局原版之间也不一致。`bench.py` 不带 `--save` 会新开一局，只用来生成存档或测内存；比对必须从同一份存档出发。
- 同一时间只能跑一个游戏实例。大型 Mod 存档的进程占用可达 14 GB。
- 测速时不要让前后两组的功能之外还有差别。影子校验、后台编译和别的重负载都会改变结果。
- **小于 15% 的单项收益用 `V3PERF_SPLIT`**，不要靠整局耗时判断。整局比较优先看指令数：无风扇的机器跑几分钟就降频，墙钟和 CPU 秒数都会变长。
- **Mod 要与存档一致**。`bench.py` 会核对存档里的 Mod 名单；用 `--content` 指定一份固定的 `content_load.json`，以免启动器里改了 Mod 组合后测到别的东西。
- 原版与补丁版交替运行，各跑至少两次。编辑器滚动大段输出也会占用一个核，测速时不要操作电脑。
- `V3PERF_DIAG` 和 `V3PERF_SHADOW` 会启用热路径计数，明显拖慢游戏，不能用于测速。
- **存档不同时，先看是不是肖像命令造成的**。界面第一次显示某个人物的肖像时，游戏会发一条命令把他的外观（`dna`）写进存档。是否显示、在哪个 tick 显示，取决于出帧时机和鼠标位置，未打补丁的游戏也一样。`compare_runs.py` 在差别只有外观和命令计数时报告“仅 N 个肖像不同”。
- **肖像命令还可能让经济数值跟着变**。游戏执行完任何一条玩家一侧的命令，都会立即重算物价和预算，此后的结果就与没有这条命令的一局略有出入，并随时间扩散。这时要用 `V3PERF_TEST_PORTRAIT` 让两局在相同的 tick 发出相同的命令，再比较存档。`V3PERF_OFF=all` 不影响这个开关，可以直接当对照组。数据见[实测数据](docs/MEASUREMENTS.md#肖像命令与存档差别)。
- 测速期间有人用键鼠会让 `pace` 退回原版，须加 `V3PERF_PACE_ALWAYS=1`。

## 开发要点

- **代码页**：原地改写后无法恢复可执行权限。复制整页、改副本，再用 `mach_vm_remap` 覆盖。
- **被内联的循环也能替换**：把挂钩点放在循环头，用 `naked` 跳板取出寄存器里的循环变量，处理后跳回原函数的指定位置，见 `migration_scan.cpp`。前提是没有别的分支跳进被改写的 16 字节，且该处没有正在使用的调用者保存寄存器（紧跟着一条 `bl` 就能保证）。
- **照抄字段读取时注意前变址**：`ldr x8, [x0, #8]!` 会同时改写 `x0`，后面的虚调用对象是 `+8` 处的子对象。漏掉它会调到别的虚函数。
- **返回值只用来和门槛比较时，不必算出精确值**：先看调用处怎么用，再决定能否用上下界提前结束，见 `movement_predict.hpp`。
- **不能让主循环整体睡眠来限帧**：下一个 tick 的命令由主循环每圈发出（`PostPartialDailyTickCommand`）。在画面函数里等满 50 ms，模拟就被锁成每 50 ms 一个 tick。只跳过画面、让循环继续转才对，见 `frame_pace.cpp`。
- **跳过画面要补时间**：动画按 `app+0x4c0`（距上一圈的秒数）推进。跳过的时间累加到下一次画面，画完再还原，因为音乐每圈都用它。
- **`sched_yield` 在 macOS 上会降低优先级**：同一个核上有别的线程要跑时，调用者的优先级最长被压低 10 ms。`mac/scripts/yield_latency.c` 可以测出差别：12 个线程抢 10 个核时，超过 95% 的时间花在 1 ms 以上的停顿里，换成 `thread_switch(MACH_PORT_NULL, SWITCH_OPTION_NONE, 0)` 不到 1%。线程数不超过核数时差别不稳定。系统函数用 `__DATA,__interpose` 替换，不必改写代码，见 `yield.cpp`。
- **采样会放大空转等待**：`sample` 反复暂停整个进程，正在互相等待的线程看上去等得更久。主线程等地图任务，采样显示占 15.5%，直接计时只有约 2%。看到大块的 `swtch_pri` 或锁等待，先用计时核实再动手。
- **入口**：改写 16 字节，搬走 4 条指令。蹦床用 x17 返回，因此入口处若已写入 x16/x17、含字面量加载或 `bc.cond`，`relocate` 会拒绝，整批不安装。
- **符号**：按函数名解析，见 `disasm.py find/show/callers`。全局变量没有稳定名字时用链接地址 `at<T>()`，由 `LC_UUID` 保证版本一致。
- **不要覆盖正在被游戏映射的 dylib**。启动器和 `bench.py` 都先复制一份再注入。
- **找热点先用 `diag` 看单 tick 最坏值**，再对准那几天用 `bench.py --start … --sample` 采样。平均采样漏掉过占一半时间的投资尖峰。
- **评分类只读阶段用 `frozen_memo.hpp` 做共享记忆**：每个阶段一个代号，槽位每代只认领一次，阶段重叠时自动停用。
- **VC 读档时偶尔崩溃，与补丁无关**。载入画面随机显示一条概念说明，Victorian Century 的“印度次大陆”说明引用了州名（`GetStateRegion`），此时还没有游戏状态，于是访问空指针。`error.log` 末尾是 `GameStateAccess._Value != EGameStateAccess::Uninitialized`。约 160 次启动遇到一次，重新读档即可；`ab.py` 遇到时会自动重跑一次。
- **原版退出时会以 -11 结束**（`mutex lock failed`），与补丁无关。判断成败看目标日期和存档。
- **`-debug_mode` 的自动存档是明文** `SAV0100`，不是 ZIP。

## 许可

与上游相同，采用 **MIT + No Capture License（MITNC-1.1，`LicenseRef-MITNC-1.1`）**，全文见 [LICENSE](../LICENSE)。它是源码可用协议，不是 OSI 开源协议。衍生作品不能改用别的协议；分发源码或编译产物时须保留版权声明和许可全文，`build.sh` 会把 `LICENSE` 一并放进 `dist-mac/`。Mac 版不使用 MinHook。
