# SmartWave 实施计划

## 1. 项目目标

SmartWave 的目标是实现一个面向 AI Agent 和脚本自动化的波形查询引擎。

第一阶段不做 GUI，不做完整数据库，不做协议自动解码，而是先完成一个稳定的核心：

- 读取 VCD 文件
- 建立信号表和变化事件索引
- 通过 SQL 查询信号、时间、值和变化区间
- 为 AI 提供稳定、只读、可限制资源的查询接口

项目的核心判断是：SQL 负责通用数据查询能力，C++ 负责波形专有语义。

## 2. 技术路线

### 2.1 语言和构建系统

建议：

- C++20
- CMake
- 单元测试使用 Catch2 或 GoogleTest
- 命令行参数解析使用轻量库，或第一版手写解析

第一版优先减少依赖，方便快速验证核心模型。

### 2.2 SQL 引擎选择

推荐优先选择 DuckDB embedded。

原因：

- 适合分析型查询
- 支持表函数扩展
- JSON 输出能力较好
- 对 AI 查询场景更自然

备选方案：

- SQLite：更轻、更传统，但分析型查询和表函数体验不如 DuckDB
- 自研 SQL parser：不建议，成本高且偏离项目目标

阶段性策略：

1. 先抽象 `SqlEngine` 接口。
2. MVP 可以先用简单命令验证核心数据结构。
3. SQL 层稳定后绑定 DuckDB。

## 3. 核心数据模型

### 3.1 信号表

内部结构：

```cpp
struct Signal {
    uint32_t id;
    std::string path;
    std::string name;
    std::string scope;
    uint32_t width;
    std::string type;
};
```

SQL 表：

```sql
signals(
  signal_id INTEGER,
  path TEXT,
  name TEXT,
  scope TEXT,
  width INTEGER,
  type TEXT
);
```

### 3.2 变化事件表

内部结构：

```cpp
struct Change {
    uint64_t time;
    uint32_t signal_id;
    Value value;
};
```

SQL 表：

```sql
changes(
  signal_id INTEGER,
  time INTEGER,
  value_text TEXT,
  value_int BIGINT,
  has_unknown BOOLEAN
);
```

### 3.3 波形元信息

SQL 表：

```sql
waveform_info(
  timescale TEXT,
  start_time INTEGER,
  end_time INTEGER,
  duration_ticks INTEGER,
  signal_count INTEGER,
  change_count INTEGER
);
```

### 3.4 Value 表示

第一版 Value 需要支持：

- 标量：`0`、`1`、`x`、`z`
- 多 bit vector
- 可转整数的值
- 含未知位的值

建议内部保留两种表示：

```cpp
struct Value {
    std::string text;
    std::optional<uint64_t> int_value;
    bool has_unknown;
};
```

后续再考虑压缩存储和大宽度总线优化。

## 4. 必须实现的基础能力

第一阶段需要实现 10 个基础能力。

### 4.1 加载 VCD

命令形式：

```bash
smartwave load sim.vcd
```

或：

```bash
smartwave sim.vcd --sql "SELECT * FROM signals LIMIT 10"
```

加载时完成：

- 解析 header
- 建立 signal registry
- 解析 value changes
- 记录起止时间
- 建立 per-signal event list

### 4.2 返回所有信号名字

SQL：

```sql
SELECT path
FROM signals
ORDER BY path;
```

### 4.3 返回总时间

SQL：

```sql
SELECT duration_ticks
FROM waveform_info;
```

### 4.4 查询某信号原始变化

SQL：

```sql
SELECT c.time, c.value_text
FROM changes c
JOIN signals s ON s.signal_id = c.signal_id
WHERE s.path = 'tb.state'
ORDER BY c.time;
```

也提供函数：

```sql
SELECT *
FROM changes_of('tb.state', 0, NULL);
```

### 4.5 查询某一时刻某信号值

函数：

```sql
SELECT *
FROM value_at('tb.state', 100000);
```

语义：

- 找到该信号在 `time <= 100000` 的最后一次变化
- 如果不存在，返回 undefined
- 不展开每个 tick

### 4.6 查询某一时刻所有信号值

函数：

```sql
SELECT *
FROM snapshot(100000);
```

语义：

- 对所有信号执行 value-at
- 返回已知值
- 可选返回 undefined 信号，后续用参数控制

### 4.7 查询某信号的值保持区间

函数：

```sql
SELECT *
FROM intervals('tb.state', 0, NULL);
```

语义：

- 将变化事件转换为 `[begin_time, end_time)` 区间
- 最后一个区间结束于 waveform end
- 不生成逐 tick 行

### 4.8 查询某信号等于某值的所有区间

函数：

```sql
SELECT *
FROM intervals_where('tb.state', 0x5, 0, NULL);
```

语义：

- 返回 value 等于 `0x5` 的保持区间
- 对含 `x/z` 的值保留精确语义

### 4.9 查询某信号在某时刻后的第一次变化

函数：

```sql
SELECT *
FROM first_change_after('tb.state', 0x10000);
```

语义：

- 查找 `time > 0x10000` 的第一条变化事件
- 使用 per-signal 时间索引，避免全表扫描

### 4.10 查询某时间窗口内发生变化的信号

函数：

```sql
SELECT *
FROM changed_between(1000, 2000);
```

语义：

- 返回窗口内至少变化一次的信号
- 可配合 SQL `DISTINCT`、`ORDER BY`、`LIMIT`

## 5. 强烈建议的第二阶段能力

### 5.1 边沿查询

函数：

```sql
SELECT *
FROM edges('tb.clk', 'rising', 0, NULL);
```

支持：

- `rising`
- `falling`
- `any`

### 5.2 时钟周期统计

函数：

```sql
SELECT COUNT(*)
FROM edges('tb.clk', 'rising', 0, NULL);
```

也可以提供快捷函数：

```sql
SELECT *
FROM clock_summary('tb.clk', 0, NULL);
```

### 5.3 按时钟边沿采样

函数：

```sql
SELECT *
FROM sample_on('tb.clk', 'rising', 'tb.state', 0, NULL);
```

用途：

- 同步逻辑调试
- 状态机采样
- valid/ready 协议分析

### 5.4 多信号条件区间搜索

函数：

```sql
SELECT *
FROM search_intervals('tb.valid = 1 AND tb.ready = 1', 0, NULL);
```

第一版可以只支持：

- `=`
- `!=`
- `AND`
- 数字、hex、binary、x、z

不急着支持：

- OR
- 算术表达式
- bit slice
- 比较运算 `>`、`<`

## 6. 项目目录规划

建议最终目录：

```text
SmartWave/
├── README.md
├── projectplan.md
├── CMakeLists.txt
├── include/
│   └── smartwave/
│       ├── vcd/
│       │   └── VcdParser.hpp
│       ├── core/
│       │   ├── Waveform.hpp
│       │   ├── Signal.hpp
│       │   ├── Value.hpp
│       │   └── Query.hpp              # 规划中
│       └── sql/
│           ├── SqlEngine.hpp
│           └── DuckDbEngine.hpp
├── src/
│   ├── main.cpp
│   ├── vcd/
│   │   └── VcdParser.cpp
│   ├── core/
│   │   └── Waveform.cpp
│   ├── sql/
│   │   ├── SqlEngine.cpp
│   │   └── DuckDbEngine.cpp
│   └── cli/
│       └── Cli.cpp
├── tests/
│   ├── fixtures/
│   ├── test_waveform_core.cpp
│   └── test_sql_interface.cpp         # 规划中
└── docs/
    └── sql_reference.md
```

## 7. 实施阶段

### 阶段 0：设计固化

目标：

- 确定 MVP 功能范围
- 确定 SQL 引擎
- 确定命令行形式
- 写清楚 SQL schema

产物：

- `README.md`
- `projectplan.md`
- `docs/sql_reference.md`

### 阶段 1：VCD Parser MVP

目标：

- 解析 `$timescale`
- 解析 `$scope` / `$upscope`
- 解析 `$var`
- 解析 scalar/vector value changes
- 生成 `Waveform` 内存结构

验证：

- 小型 fixture VCD
- 多 scope
- 多 bit vector
- 初始 `$dumpvars`
- 时间递增变化

### 阶段 2：核心查询 API

目标：

- `list_signals()`
- `changes_of()`
- `value_at()`
- `snapshot()`
- `intervals()`
- `intervals_where()`
- `first_change_after()`
- `changed_between()`

验证：

- 每个 API 单测
- 时间边界测试
- undefined 测试
- x/z 测试

### 阶段 3：SQL 接口

目标：

- 注册 `signals`
- 注册 `changes`
- 注册 `waveform_info`
- 注册核心 table functions
- 支持 SQL 查询输出 JSON

验证：

- README 中的 SQL 示例可运行
- 错误 SQL 返回清晰错误
- 默认 limit 生效
- 只读约束生效

### 阶段 4：索引和性能

目标：

- 每个 signal 的 changes 按 time 存储
- `value_at()` 使用二分查找
- `first_change_after()` 使用二分查找
- `intervals()` 顺序扫描单个 signal
- `snapshot()` 第一版可全信号二分，后续再优化

性能目标：

- 小 VCD 秒级加载
- 中型 VCD 查询毫秒到秒级
- 避免对单信号查询做全局 changes 扫描

### 阶段 5：AI 可用性

目标：

- JSON 输出稳定
- 错误信息可被 AI 修正
- SQL schema 可查询
- 提供 `HELP` 或内置 schema 文档

建议命令：

```bash
smartwave sim.vcd --schema
smartwave sim.vcd --sql "SELECT path FROM signals LIMIT 20"
smartwave sim.vcd --sql-file query.sql
```

### 阶段 6：高级查询

目标：

- `edges()`
- `clock_summary()`
- `sample_on()`
- `search_intervals()`
- 简单 valid/ready 协议提取

## 8. 风险和设计约束

### 8.1 不展开逐 tick 数据

不能把稳定值展开成每个 tick 一行，否则大波形会爆炸。

正确做法：

- raw changes 存事件
- value 查询用二分
- 持续状态用 interval 表达

### 8.2 SQL 不能承担所有波形语义

普通 SQL 不擅长表达：

- 某时刻最近一次赋值
- 状态保持区间
- 多信号时间对齐
- 时钟边沿采样

这些必须由 C++ table function 实现。

### 8.3 大宽度总线

`uint64_t` 无法表示所有总线。

策略：

- `value_text` 永远保留
- `value_int` 只在可安全转换时提供
- 超过 64 bit 或含 x/z 时，`value_int = NULL`

### 8.4 信号名匹配

第一版建议 SQL 使用精确 path。

后续再增加：

- glob 匹配
- case-insensitive 匹配
- signal alias

### 8.5 资源控制

AI 查询必须有限制：

- 默认 `LIMIT`
- 查询超时
- 最大输出行数
- 只读 SQL
- 禁止写文件

## 9. 第一版验收标准

第一版完成时，以下查询必须能运行：

```sql
SELECT path FROM signals ORDER BY path;
```

```sql
SELECT duration_ticks FROM waveform_info;
```

```sql
SELECT * FROM value_at('tb.state', 100000);
```

```sql
SELECT path, value_text FROM snapshot(100000) ORDER BY path;
```

```sql
SELECT * FROM first_change_after('tb.state', 0x10000);
```

```sql
SELECT * FROM intervals_where('tb.state', 0x5, 0, NULL);
```

```sql
SELECT * FROM changed_between(1000, 2000);
```

并且需要满足：

- 小型 VCD fixture 测试通过
- JSON 输出稳定
- 错误信息清晰
- 所有 SQL 查询只读
- README 示例可执行

## 10. 推荐下一步

下一步建议按这个顺序推进：

1. 创建 CMake 项目骨架。
2. 实现最小 VCD parser。
3. 用内存结构完成 `signals`、`changes`、`waveform_info`。
4. 先不接 SQL，直接写 C++ 单测验证 `value_at()` 和 `snapshot()`。
5. 再接入 DuckDB table functions。
6. 最后补齐 CLI 和 JSON 输出。
