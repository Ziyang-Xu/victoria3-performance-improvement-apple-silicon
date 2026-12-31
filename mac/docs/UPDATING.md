# 游戏、DLC 或 Mod 更新后怎么办

补丁按函数名和固定地址接入游戏，只认一个版本。**游戏一更新，它就自动停用，按原版运行，不会损坏存档。** 本文说明怎样查出哪些代码要改、怎样改、怎样确认改对了。

## 先判断是哪种更新

| 更新了什么 | C++ 代码 | 要做的事 |
|---|---|---|
| 只有 Mod | 不用改。补丁不读 Mod 的内容，只替换游戏自己的函数 | 跑一遍[校验](#4-校验) |
| DLC，游戏程序没变 | 不用改 | 跑一遍校验，留意[数量上限](#内容变多会怎样) |
| 游戏本体，包括随 DLC 发布的大版本 | 大多只需换地址，少数函数要重新核对 | 按下面的步骤做 |

不确定时运行下面的命令，它会列出与上次测试相比变了的游戏版本、DLC 和 Mod，以及 C++ 代码要不要改：

```sh
python3 mac/scripts/check_update.py
```

## 步骤

### 1. 确认旧版程序还在

比较需要补丁所针对的旧版游戏程序。它保存在 `.local/builds/`（不入库），每次适配完新版后用 `check_update.py keep` 再存一份。要是丢了，在 Steam 的“属性 → 测试版”里换回旧版本，运行一次 `keep`，再换回来。

同时看一下上游仓库有没有针对新版的更新：`git fetch upstream && git log --oneline HEAD..upstream/main`。上游针对新版改了哪些功能，往往就是这次变动大的地方。

合并上游（`git merge upstream/main`）通常不碰 `mac/`，只有 `mac/src/ship_queue.hpp` 引用了一个上游头文件，上游搬动目录时要跟着改路径。合并后运行 `mac/build.sh` 就能发现。

### 2. 自动更新能确定的部分

```sh
python3 mac/scripts/check_update.py          # 只看
python3 mac/scripts/check_update.py apply    # 写进 mac/src，之后用 git diff 过目
```

它把旧版和新版里补丁用到的约 400 个函数逐条指令比较，并由没有变的函数推出 160 多个固定地址的新位置。结果分三类：

| 结果 | 含义 | 处理 |
|---|---|---|
| 不用改 | 函数内容相同，补丁按名字能找到 | 无 |
| 只需换地址或名字 | 函数内容相同，只是搬了位置 | `apply` 已改好 |
| 要看代码 | 见下一节，逐条列出 | 人工核对 |

### 3. 核对“要看代码”的部分

先看差别，再决定怎么改。名字可以只写一部分：

```sh
python3 mac/scripts/check_update.py diff CPop::MergePops
python3 mac/scripts/disasm.py show 函数名        # 新版的完整反汇编
python3 mac/scripts/disasm.py callers 函数名     # 谁在调用它
```

| 列出的内容 | 常见原因 | 怎么做 |
|---|---|---|
| `变了`，只差几个偏移量 | 游戏给对象加了字段，后面的字段整体后移 | 在对应的 `.cpp`/`.hpp` 里改偏移常量。同一个对象的偏移常常出现在几个文件里，用 `grep` 一并找出 |
| `变了`，多了或少了一段逻辑 | 游戏改了规则 | 按 [PORTING.md](PORTING.md) 里该功能的说明，把新逻辑补进替换代码。看不懂就先停用 |
| `变了`，只差一个小整数 | 断言或日志里的行号 | 不用改 |
| `没有了` | 改名、参数变了，或被编译器合并进调用者 | 用 `disasm.py find` 找相近的名字；找不到就看旧版的调用者现在长什么样 |
| `间接` | 函数本身没变，但它调用的函数变了 | 看替换代码是否重写了那部分逻辑。只是照样调用它，就不用改 |
| `地址 … （推测）` 或 `?` | 所在函数变了 | 用 `disasm.py show` 找到对应的指令，手工填写。钩在函数中间的跳板还要核对用到的寄存器 |

**一时改不完的功能先停用**，其余照常可用：在 `mac/src/main.cpp` 的 `features[]` 里注释掉它那一行。停用一项只会慢一点，不影响结果。先从 [README 的排行表](../README.md#每项改动快了多少)靠前的几项改起，排在后面的可以慢慢来。但下面几个文件被许多功能共用，要最先改好：`runtime.*`、`objects.hpp`、`db_access.*`、`modifier_table.hpp`、`goods_view.hpp`、`pop_column.hpp`、`memory_file.hpp`、`features.hpp`。

### 4. 校验

游戏本体更新时，先把 `check_update.py` 输出的新 `kGameUuid` 填进 `mac/src/main.cpp`，补丁才会启用。**核对完再填**：它是防止补丁接错位置的唯一一道锁。然后：

```sh
mac/build.sh                          # 编译，并运行全部离线测试
python3 mac/scripts/verify.py         # 六个场景，约 10 分钟，游戏在后台运行
```

`verify.py` 发现游戏、DLC 或 Mod 变过，会先用未打补丁的游戏重做对照存档，再对每个场景跑两局：一局让原版与新代码同时计算、逐项比对，一局照玩家的方式运行。两局的最终存档都要与原版一致，自动存档的两种写法要逐字节相同。

- **有几处不一致**：`verify.py 场景 --features 功能名 --every 1` 每次调用都比，日志在 `.local/runs/` 最新的文件夹里。
- **日志写 `inactive`**：`game_build_mismatch` 是 UUID 没改，`missing_symbols` 是有名字找不到，`hook_failed` 是某个函数的开头不能改写。
- **存档不同但没有不一致**：多半是次序或漏掉的副作用。用 `V3PERF_OFF=功能名` 逐个排除，见 [PORTING.md](PORTING.md)。
- **崩溃**：先确认未打补丁的游戏是否也崩。原版退出时本来就会以 -11 结束，与补丁无关。
- **旧场景读不了**：Mod 大更新后旧存档可能失效。用新版开一局，把存档放进 `.local/saves/`，改 `.local/scenes.json` 里对应的 `save`、`start` 和 `until`。

### 5. 收尾

```sh
python3 mac/scripts/check_update.py record    # 记下这次测试通过的游戏、DLC 和 Mod 版本
python3 mac/scripts/check_update.py keep      # 留一份新版程序，供下次比较
python3 mac/scripts/play.py --check
```

再改文档里的版本号（`grep -rn '1.15.3\|27028128' mac`），提交 `mac/`。速度变化大的功能，在 `mac/scripts/gains.py` 里改它那一行再运行一次。

## 内容变多会怎样

DLC 和 Mod 会增加商品、人口类型、文化、兵种。补丁里按固定数量留的位置都有检查，**超过时那一部分自动退回原版的算法**，结果不变，只是不再加速。明显变慢时先对照这张表：

| 上限 | 位置 | 超过后 |
|---|---|---|
| 商品 128 种 | `goods_view.hpp`、`trade_memo.hpp`、`pop_orders.cpp` | 退回原版。原版的商品池本身也只有 128 位 |
| 食品表：商品 256 种，财富 128 级 | `food_info.hpp` | 退回原版 |
| 人口类型 24 种 | `dependents.cpp`、`workforce.cpp` | 退回原版 |
| 人口类型 32 种 | `pop_strength.cpp` | 退回原版 |
| 州 8,192 个 | `dependents.cpp` | 超过的州退回原版 |
| 一种需求可替代的商品 32 种 | `substitution.hpp` | 退回原版 |
| AI 目标 57 种 | `goal_turns.cpp` | 这个数写在游戏程序里，只随游戏本体变 |

## 比对工具的原理和局限

- 同一段代码换个位置，机器码也会变，因为调用和取数据用的是相对距离。`check_update.py` 把调用目标换成函数名、去掉数据的地址，再逐条比较；对象里的偏移量和常数保留，所以字段移动一定会显示为“变了”。
- 固定地址由没有变的函数推出：旧版哪几条指令指向它，新版同样位置的指令指向哪里。多处结果不一致时只作“推测”，不会自动写入。
- **它看不出的情况**：函数一字未变，但它读的数据含义变了；或替换代码里合并了多个函数，而更深一层的函数变了（只检查直接调用的一层）。所以比对全部通过，仍要跑 `verify.py`。
- 工具本身由 `mac/tests/check_update_test.py` 检验：用两个小程序模拟更新前后，确认搬动、修改、删除、改名各能正确识别。`build.sh` 会运行它。还没有遇到真正的新版游戏，第一次使用时多留意推测的地址。

## 交给 AI 做

把下面这段话发给它即可：

> 《维多利亚 3》更新了。按 `mac/docs/UPDATING.md` 从头做到尾：先跑 `check_update.py`，能自动改的自动改，“要看代码”的逐条核对，拿不准的先停用并告诉我；然后 `mac/build.sh`、`verify.py` 全部通过，再 `record`、`keep`，更新文档里的版本号并提交。不要重新采样，也不要做新的优化。
