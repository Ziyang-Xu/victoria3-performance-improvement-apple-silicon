#!/usr/bin/env python3
"""Rewrites the table of what each feature saves, at the start of mac/README.md.

The seconds are estimates for one run of VC 1878 (23 days), put together from docs/MEASUREMENTS.md:
  整局  whole runs with and without the feature, or its group
  计时  the game's code and the new code timed in the same run (work spread over threads counts a sixth)
  折算  carried over from another scene, or from the share in a sampling
Add a row for a new feature, or correct one, and run the script again.
"""
from pathlib import Path
import re

START, END = 128.2, 7.4  # seconds without the patch (first run, machine still cool) and with all of it
SHOWN = 20
ROWS = '''
ship_queue 67.7 整局 造船队列判重由平方级改为线性，舰船维护只统计一次
frame_pace 6.0 整局 最高速时限制画面帧数，并对齐 tick 的开头
pop_set 4.1 计时 从利益集团和政治运动移除人口时不再从头找
pace 4.0 折算 无操作时，tick 中途少让画面插队
state_trades 3.9 计时 各州选贸易时沿用上一轮的试算
migration_scan 2.4 计时 挑选移民时每种文化只筛一次全州人口
unit_supply 2.3 计时 军队补给按单位种类算一次再乘个数
queue_valid 2.3 计时 重新校验建造队列时边校验边计数
migration_lookup 1.7 折算 查文化数值时不再复制整张表
ship_usage 1.7 整局 顶栏“造船用量”每次刷新只统计一遍舰船
movement_predict 1.6 计时 新政治运动的支持率，结论已定就停
invest 1.3 折算 投资评分里不变的查询只算一次
goods 1.3 折算 读取商品数量时直接看位图
route_memo 1.2 计时 AI 同一次思考里重复的路线只搜一次
dead_pop 1.1 整局 消失的人口从名单里除名不再从头找
order_memo 0.9 折算 逐笔下单期间沿用建造效率、成本和校验结果
invest_parallel 0.9 折算 投资打分由所有核心一起预先算好
migration_table 0.75 计时 每种文化的移民目的地只排一次
gui_pace 0.7 计时 界面文字和数值不再每帧刷新
legitimacy 0.6 折算 各国合法性由所有核心一起算
unit_count 0.6 折算 征召兵实力每支部队只点一次名
after_order 0.6 计时 每下一单只整理受影响的部分
food_info 0.5 整局 每种文化的食品表换成短记录，少解压内存
need_pack 0.35 整局 每周用到的购物清单搬到一起，少解压内存
migration_sort 0.5 计时 移民目标州排序时每个州只评分一次
unit_number 0.5 折算 新部队编号由排序查找改为线性查找
balance 0.5 整局 任务切小，长的先做，交给快的核心
army_power 0.46 计时 批量调动部队时战力只在最后重算
hidden_routes 0.35 计时 不再为看不见的行军路线摆模型
substitution 0.35 计时 预测替代消费只取用到的几种商品
pop_strength 0.35 计时 汇总政治力量时跳过没有支持者的人口
lookups 0.35 折算 几十个最常用的小函数就地精简
communities 0.32 计时 查找州里的文化社群先看小表
day_lists 0.3 计时 每日人口名单攒到用时一次改好
pop_orders 0.3 计时 汇总人口消费时不复制购物清单，成批取数据
profession_cap 0.3 折算 缓存职业人数上限的对数计算
path_reach 0.3 计时 走不通的路线提前判定
wake 0.3 折算 模拟线程与主线程立即互相唤醒
unit_modifier 0.3 计时 部队数值不再生成没人看的说明文字
movement_support 0.28 计时 统计政治运动支持者只走一遍
modifier_add 0.25 计时 合并加成时整块处理，表不再越用越大
goods_pool 0.25 折算 商品表的加减按位图处理
workforce 0.25 折算 建筑的雇员合计随改随加，不再重数
dependents 0.25 计时 分配受抚养人口：同州的人按文化排好，记住人数和阶层
map_pace 0.2 整局 镜头静止时放慢地图模型的更新
sol_modifiers 0.33 折算 算生活水平时不争抢引用计数，名牌占比每份清单只算一次
yield 0.2 折算 等待并行任务时不降低优先级
db_access 0.2 整局 记住 195 个数据库的位置
naval 0.2 折算 舰队登陆效率只算一次
merge_target 0.2 折算 找能并入的人口时提前取数据
merge_order 0.17 计时 合并小人口前排序，人数只读一次
votes 0.15 计时 计票时成批取数据
merge_support 0.15 计时 合并支持者先算好再一次写入
ship_stats 0.15 计时 舰船数值不再生成说明文字
battle_units 0.07 计时 战斗伤亡查士兵来处时，先给参战部队做标记
prestige_cost 0.1 折算 特色商品占比不再重扫明细
flag_strings 0.1 折算 查标记文字不取全局锁
script_checks 0.1 折算 脚本条件接受的类型只算一次
hire_room 0.1 折算 招工时能并入的人口每个职位只列一次
goal_turns 0.1 折算 记住 AI 目标多久轮到一次
supply_path 0.1 折算 补给寻路改用紧凑的路网副本
migrant_sort 0.1 计时 想移民的人群只排新添的几条
model_list 0.1 计时 拆装地图模型从名单末尾找
sea_distance 0.1 折算 记住海岸到港口和总部的距离
goal_split 0.08 计时 把一个国家的外交态度拆开并行
buy_package 0.14 计时 每种文化的购物清单只查一次份额和单价
pop_ahead 0.05 计时 更新忠诚度和满意度时成批取加成
pop_money 0.03 计时 求人口收支时不为说明文字做准备
journal_find 0.06 计时 查某条日志先看“种类到位置”的表
named_links 0.05 折算 脚本里写死的名字只查一次数据库
lobbies 0.05 折算 提前并行检查游说团的存续条件
neighbours 0.05 折算 记住每个州邻接的州
gui_counts 0.05 折算 军队标记排序时每支军队只数一次
law_memo 0.03 折算 同一次思考里法律能否写进条约只查一次
objectives 0.02 计时 AI 能定哪些目标先并行问好
journal_scan 0.01 计时 每天轮到哪些日志先查小表
home_seas 0.01 计时 记住舰队母港海域
'''


def main():
    rows = sorted((line.split(' ', 3) for line in ROWS.strip().splitlines()), key=lambda r: -float(r[1]))
    total = sum(float(r[1]) for r in rows)
    scale = (START - END) / total
    print(f'{len(rows)} rows, {total:.1f} s, the whole is {START - END:.1f} s: scaled by {scale:.3f}')
    head = ['| | 改动 | 做了什么 | 省下 | 这一步 | 累进 | 依据 |', '|---:|---|---|---:|---:|---:|---|']
    lines, now = [], START
    for i, (name, saved, basis, what) in enumerate(rows, 1):
        before, now = now, now - float(saved) * scale
        seconds = f'{float(saved):.1f} 秒' if float(saved) >= .095 else f'{float(saved):.2f} 秒'
        gain = before / now
        step = f'{gain:.2f}×' if gain >= 1.995 else f'+{(gain - 1) * 100:.1f}%'
        lines.append(f'| {i} | `{name}` | {what} | {seconds} | {step} | {START / now:.2f}× | {basis} |')
    block = [*head, *lines[:SHOWN], '', f'<details><summary>第 {SHOWN + 1} 到 {len(rows)} 项</summary>', '', *head, *lines[SHOWN:], '', '</details>']
    path = Path(__file__).parents[1] / 'README.md'
    text = path.read_text()
    new, n = re.subn(r'(<!-- gains -->\n).*?(\n<!-- /gains -->)', lambda m: m[1] + '\n'.join(block) + m[2], text, flags=re.S)
    if n != 1:
        raise SystemExit('README.md has no place for the table')
    path.write_text(new)


if __name__ == '__main__':
    main()
