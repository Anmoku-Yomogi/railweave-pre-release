# RailWeave 核心架构与数据模型设计文档

本文档基于 [ProjectPlan.md](file:///d:/CODE/Project/RailWeave/ProjectPlan.md) 的总体定位与设计原则，结合多视图布局、命令系统与数据一致性规范，明确**核心架构分层**、**各核心实体的字段定义与作用**、**图形与业务映射边界**以及**分级校验与持久化规则**，作为后续代码实现的直接依据。

---

## 一、总体分层架构

系统采用严格的分层与关注点分离设计，确保核心数据模型不依赖任何 Qt 图形组件，绘图布局不污染铁路拓扑，同时通过 `Application Layer` 统一协调命令执行与数据变更通知：

```text
+-----------------------------------------------------------------------+
|                          GUI / Editor Layer                           |
|  Qt Widgets · 独立编辑器上下文 (Network Editor / Diagram Editor)       |
|  QGraphicsView / QGraphicsItem（仅作数据投影，不作为数据源）             |
+-----------------------------------------------------------------------+
                                   |  触发 EditorCommand
                                   v
+-----------------------------------------------------------------------+
|                           Application Layer                           |
|  统一命令执行 (Undo/Redo) · 编辑工作流 · 事务控制 · DataChangedEvent 通知 |
+-----------------------------------------------------------------------+
          |                        |                        |
          v                        v                        v
+-------------------+   +---------------------+   +---------------------+
|  Business Logic   |   |    Visualization    |   |  Validation /       |
|  PathFinder       |   |  ViewModel /        |   |  Persistence        |
|  RunTimeEstimator |   |  DisplayData        |   |  分级校验           |
|  TimetableService |   |  NetworkRenderer    |   |  JSON Parser/Writer |
|  ConflictChecker  |   |  DiagramRenderer    |   |  原子保存与版本迁移  |
+-------------------+   +---------------------+   +---------------------+
          |                        |                        |
          +------------------------+------------------------+
                                   v
+-----------------------------------------------------------------------+
|                            Core Data Layer                            |
|  纯 C++ 核心数据模型（不依赖 Qt）：                                     |
|  RailwayNetwork · TrainType · TrainNumberRange · Train · Schedule ·   |
|  NetworkLayouts · DiagramConfigs                                      |
+-----------------------------------------------------------------------+
```

### 核心架构边界约束
1. **Core Data 与 Persistence 保持纯 C++**：不依赖 `QtWidgets` / `QtGui`（建议使用标准库 + `nlohmann/json`），使核心逻辑、校验与单元测试可脱离 Qt 事件循环独立运行。
2. **拓扑与布局严格分离**：坐标、控制点、颜色等视觉信息保存在独立的多套 `NetworkLayout` 中，不写入 `Station` 或 `Section`。
3. **单一权威来源**：
   - `RailwayNetwork` 是拓扑连接关系的唯一权威（运行时邻接表仅为派生缓存）。
   - `Section.sectionNetId` 是区间归属的唯一权威（不在 `SectionNet` 中持久化第二份成员列表）。
   - `QGraphicsItem` 仅持有对应实体的 ID 并反映 `NetworkLayout` / `ViewModel`，绝不将 `QGraphicsItem::pos()` 作为唯一数据源。
4. **独立编辑上下文**：`Network Editor`（二维空间编辑器）与 `Diagram Editor`（时间—路径编辑器）各自拥有独立的交互与坐标计算逻辑，仅共用工程管理、核心数据、`EditorCommand` 与属性面板框架。

---

## 二、Core Data：通用基础约定

| 约定项 | 设计方案 | 作用与原因 |
| :--- | :--- | :--- |
| **实体 ID** | 唯一标识符（`StationID` / `SectionID` / `SectionNetID` / `LineID` / `TrainTypeID` / `TrainID` / `OccurrenceID` / `ScheduleID` / `LayoutID` / `DiagramID` / `NumberRangeID`，均基于 `std::string`） | 所有实体通过 ID 建立关联，避免因创建顺序或数组下标变化导致引用失效，且便于工程合并与导入。 |
| **绝对时刻 (`ServiceTime`)** | **使用 `int64_t` 秒数**（以运营日 `00:00:00` 为基准，允许 `>= 86400` 即 `24:00` 之后） | 表示运营日内的时间点（如到达、出发、通过时刻）。避免使用会按 24 小时回绕的 `QTime`，原生支持跨午夜运行列车，显示时再格式化为 `HH:mm` 或 `HH:mm:ss`。 |
| **持续时间 (`Duration`)** | **使用 `int64_t` 非负秒数** | 表示时间长度（如 `Section.baseRunTime`、`Section.minHeadway`、停站时间）。与 `ServiceTime` 类型隔离，防止误将时间长度当作时钟时刻格式化或将两个时刻相加。 |
| **空时间/缺失状态** | 使用 `std::optional<ServiceTime>` / `std::optional<Duration>` | 明确区分“始发无到达时间 / 终到无出发时间 / 未设置”与 `00:00:00` 或 `0` 秒。 |

---

## 三、Core Data：路网拓扑域

### 1. `Station`（车站）
表示铁路网络中的一个车站节点，**只描述车站自身属性，不保存坐标与全局线路顺序**。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `StationID` | 必填 | 车站全局唯一标识。 |
| `name` | `std::string` | 必填 | 车站正式名称（如 `"北京南"`）。 |
| `shortName` | `std::string` | `""` | 车站简称或站码（可选），用于运行图紧凑标注、车站时刻表或 OCR 模糊匹配。 |
| `level` | `int` | `0` | **车站等级（范围 `0–10`）**。`0` 为最低等级，由用户输入；在 GUI 中显示为“车站规模”，供后续自动化排图规则使用（如“自动通过 0 级车站”）。 |
| `notes` | `std::string` | `""` | 备注信息（可选）。 |

### 2. `StationLevelConfig`（车站等级名称配置）
项目级配置对象（**不存储在单个 `Station` 内**），负责将 `0–10` 的数字等级映射为可读规模名称，确保全网展示统一。

| 字段名 | 类型 | 作用说明 |
| :--- | :--- | :--- |
| `levelNames` | `std::array<std::string, 11>` | 索引 `0–10` 对应的规模名称。系统内置默认映射（如 `0:"极小"`, `1:"微"`, `2:"较小"`, `3:"小"`, `4:"中下"`, `5:"中等"`, `6:"中上"`, `7:"较大"`, `8:"大"`, `9:"特大"`, `10:"枢纽"`），允许用户自定义修改。 |

### 3. `Section`（物理区间）
表示两个车站之间的一条独立物理区间资源（类似站间的一条“股道/通道”）。同一对车站之间允许存在多条 `Section`。

> **轻量化简化说明**：已移除独立的 `routeCost` 寻路偏好字段与物理米数；`PathFinder` **不依赖任何时间或长度权重**，直接基于线路网络拓扑（最少区间数 / 等权最短路径）计算最短路径。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `SectionID` | 必填 | 区间全局唯一标识。 |
| `name` | `std::string` | `""` | 区间名称或股道标识（如 `"上行正线"`、`"快线"`），用于同站间多区间辨识，可为空。 |
| `startStationId` | `StationID` | 必填 | 区间起始端点车站 ID。 |
| `endStationId` | `StationID` | 必填 | 区间结束端点车站 ID。 |
| `baseRunTime` | `std::optional<Duration>` | `nullopt` | **基准运行时间（持续时间，秒）**：仅用于 `RunTimeEstimator` 估算高等级列车通过时间或自动填充缺失时刻（不参与 `PathFinder` 寻路）。可由用户设定，或通过“基准车次（如最低等级各停列车）”显式校准。 |
| `direction` | `SectionDirection` | `Bidirectional` | 通行方向限制枚举：`Bidirectional`（双向）、`ForwardOnly`（仅 `start -> end`）、`BackwardOnly`（仅 `end -> start`）。 |
| `sectionNetId` | `SectionNetID` | 必填 | **区间归属的唯一权威字段**：指向所属的 `SectionNet` ID（一个 `Section` 只能归属一个 `SectionNet`）。 |
| `minHeadway` | `std::optional<Duration>` | `nullopt` | 最小追踪间隔（秒，预留字段），供后期冲突检测使用。 |

### 4. `SectionNet`（区间逻辑管理集合）
用于对物理区间进行逻辑分组与路网筛选（如区分“默认路网”、“快线网”、“货运外绕线”），**不承担全局路径顺序职责，不持久化重复的 `sectionIds` 列表**。

> **初始化与默认模式**：取消原 `CoreNet` 与 `SubNet` 的初始化设定，新建工程时系统仅默认创建一个 **`DefaultNet`**，且**默认开启复线模式（`isDoubleLine = true`）**。首次在两站之间新建区间时，无论是建双向单线还是建对向双线，都可以直接放入 `DefaultNet` 中，避免语义混乱。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `SectionNetID` | 必填 | 集合唯一标识。 |
| `name` | `std::string` | 必填 | 集合名称（默认集合为 `"DefaultNet"`，用户可新建自定义名称）。 |
| `isDoubleLine` | `bool` | `true` | **单/复线模式标识**：`false (0)` 表示单线网，`true (1)` 表示复线网。 |
| `isDefault` | `bool` | `false` | 标记是否为系统默认创建的 `DefaultNet`。 |

> **`isDoubleLine` 的站间约束说明**：
> - **`isDoubleLine == false`（单线网）**：任意两站 `{A, B}` 之间最多允许存在 **1 条** `Section`（默认创建为 `Bidirectional` 双向通行，以确保单线可双向行车；也可手动设为单向）。
> - **`isDoubleLine == true`（复线网）**：校验时基于规范化站对 `{A, B}` 的**实际物理通行方向**（避免因两条区间 `start/end` 端点书写顺序相反导致语义反转），合法组合如下：
>
> | 站间 `Section` 数量 | 合法组合（按实际物理通行方向） |
> | :--- | :--- |
> | **0** | 空 |
> | **1** | 任意单条：`Bidirectional` / 仅 `A→B` / 仅 `B→A`（兼容局部单线区间或绘制中间态） |
> | **2** | 必须为 **1 条仅允许 `A→B` + 1 条仅允许 `B→A`**（两条独立反向轨道，不允许同向或包含 `Bidirectional`） |
> | **3 及以上** | 不允许 |

> **后续扩展预留**：当前 `isDoubleLine` 作为 `SectionNet` 级别的全局属性，要求同一集合内所有站间遵循统一的单/复线模式。若未来需要支持同一线路中部分区间单线、部分区间复线的混合场景（如"单改复"过渡段），可将单/复线属性下沉到**站对级别**。当前阶段校验接口应避免将 `isDoubleLine` 硬编码为唯一判断路径，以便后续平滑扩展。

### 5. `Line`（逻辑线路）
表示一条有序的逻辑铁路线路，承担“组织车站与区间顺序”的职责。

| 字段名 | 类型 | 作用说明 |
| :--- | :--- | :--- |
| `id` | `LineID` | 逻辑线路唯一标识。 |
| `name` | `std::string` | 线路名称（如 `"京沪线"`）。 |
| `stationIds` | `std::vector<StationID>` | 有序车站 ID 列表（长度为 `N`）。 |
| `sectionIds` | `std::vector<SectionID>` | 与相邻车站严格对应的有序区间 ID 列表（长度必须为 `N - 1`）。显式指定在多复线情况下该线路实际走哪一条 `Section`。 |
| `parentLineId` | `std::optional<LineID>` | 可选父线路 ID，用于将支线在界面上归组到主线下管理，同时保持每条 `Line` 本身仍是线性有序结构。 |

### 6. `RailwayNetwork`（顶层路网容器与统一查询接口）
整个铁路基础数据的唯一权威容器。内部维护**运行时派生索引**（邻接表及 `SectionNet -> SectionID` 反向索引，不持久化，随增删改同步更新），并对外提供统一查询接口，禁止外部模块直接操作内部索引结构：

- **数据存储**：`stations`、`sections`、`sectionNets`、`lines`、`stationLevelConfig`。
- **统一拓扑查询接口**：
  - `getStation(StationID)` / `getSection(SectionID)` / `getSectionNet(SectionNetID)`
  - `getConnectedSections(StationID)`：获取与指定车站相连的所有区间
  - `getAdjacentStations(StationID)`：获取相邻车站列表
  - `getSectionsBetween(StationID a, StationID b)`：获取两站之间的所有平行区间
  - `getSectionsInNet(SectionNetID)`：通过派生索引快速获取某逻辑集合下的所有区间

---

## 四、Core Data：列车与时刻域

> **架构精简说明**：已移除 `Vehicle` 实体及车辆性能/动力学相关数据，轻量化聚焦于列车种别、路径与时刻表呈现；编组信息作为 `Train` 上的可选纯文本备注。

### 1. `TrainType`（列车种别）
管理列车等级、时刻表简称与两层分类继承关系。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `TrainTypeID` | 必填 | 种别唯一标识。 |
| `name` | `std::string` | 必填 | 完整种别名称（如 `"特急"`、`"特急西海"`、`"各停"`）。 |
| `diaName` | `std::string` | `""` | **时刻表简称**（如 `"特"`、`"西海"`、`"普"`），用于在运行图与“查看车站时刻表”功能中简洁展示。 |
| `parentTypeId` | `std::optional<TrainTypeID>` | `nullopt` | **父种别 ID**。用于分层管理（如 `"特急西海"` 的父种别为 `"特急"`）。严格限制为**最多两层**：拥有 `parentTypeId` 的种别不能再作为其他种别的父种别。 |
| `level` | `int` | `0` | **种别等级**（如 `各停=0`, `快速=3`, `特急=6`）。若存在 `parentTypeId`，则**与父种别共享同一等级**（以父种别为准）。 |
| `defaultStopLevel` | `int` | `0` | 自动化排图时的默认停站车站等级阈值（预留）：例如设为 `5` 时，自动排图默认仅停靠 `Station.level >= 5` 的车站，其余自动设为通过。 |
| `runTimeFactor` | `double` | `1.0` | 运行时间缩放系数（预留）：供 `RunTimeEstimator` 结合 `Section.baseRunTime` 估算不同等级车种的区间运行时间。 |
| `color` | `std::string` | `"#000000"` | 运行图默认显示颜色（子种别可继承父种别或单独覆盖）。 |
| `lineStyle` | `LineStyleEnum` | `Solid` | 运行线型（实线/虚线/点划线等）。 |

### 2. `RouteOccurrence` 与 `TrainRoute`（列车实际运行路径）
用于精确表达环线、折返、三角线等**同一车站被多次经过**的路径。

- **`RouteOccurrence`**（单次过站节点）：
  - `occurrenceId` (`OccurrenceID`)：本次访问在路径中的唯一标识。
  - `stationId` (`StationID`)：对应的车站 ID。

> **`occurrenceId` 生成与稳定性约定**：
> - 采用 UUID 或单调递增且**从不复用**的序号，保证在工程生命周期内全局唯一。
> - 路径编辑（插入、删除中间站点）时，**未受影响的站点保持原 `occurrenceId` 不变**，仅为新增站点分配新 ID。
> - 此稳定性是 `ScheduleRecord.occurrenceId` 引用完整性的基础：只要 `occurrenceId` 不变，对应的时刻绑定即可在路径编辑和 Undo/Redo 过程中安全保留。
> - 序列化与反序列化时直接持久化 `occurrenceId`，加载后不重新生成。
- **`TrainRoute`**（列车完整路径）：
  - `occurrences` (`std::vector<RouteOccurrence>`)：有序的车站访问列表（长度 `N`）。
  - `sectionIds` (`std::vector<SectionID>`)：相邻访问之间实际经过的有序区间列表（长度 `N - 1`）。
  - `directions` (`std::vector<TraversalDirection>`)：每段区间在该路径中的实际行进方向（`StartToEnd` 或 `EndToStart`）。
  - `anchorOccurrenceIds` (`std::vector<OccurrenceID>`)：用户显式锁定的必经/折返节点 ID（可选持久化，供自动重算路径时保留关键锚点）。

### 3. `ScheduleRecord` 与 `Schedule`（列车时刻表）
- **`ScheduleRecord`**（单站时刻记录）：

| 字段名 | 类型 | 作用说明 |
| :--- | :--- | :--- |
| `occurrenceId` | `OccurrenceID` | **绑定到 `TrainRoute` 中的具体某次访问**，而不是仅绑 `StationID`，从而准确区分同一车站的多次到发。 |
| `stationId` | `StationID` | 对应的车站 ID（用于快速检索与一致性校验）。 |
| `arrivalTime` | `std::optional<ServiceTime>` | 到达时刻（秒，可为空）。 |
| `departureTime` | `std::optional<ServiceTime>` | 出发时刻（秒，可为空）。 |
| `stopType` | `StopType` | 停站状态枚举：`Stop`（停车）、`Pass`（通过）、`None`（无对应时刻）。 |
| `platform` | `std::string` | 停靠站台/股道文本（可选预留，如 `"1"`、`"3B"`，纯展示用，供车站时刻表显示）。 |

> **`StopType` 与到发时刻的明确语义约定**（避免同一状态出现多种数据表达）：
> - **始发站 (`Stop`)**：`arrivalTime` 为空，`departureTime` 有值。
> - **中间停车站 (`Stop`)**：`arrivalTime` 有值，`departureTime` 有值（允许相等表示零秒技术停车，一般 `arrivalTime <= departureTime`）。
> - **通过站 (`Pass`)**：统一使用 `departureTime` 记录通过时刻，`arrivalTime` 为空。
> - **终到站 (`Stop`)**：`arrivalTime` 有值，`departureTime` 为空。
> - **无时刻 (`None`)**：`arrivalTime` 与 `departureTime` 均为空。

- **`Schedule`**（整趟列车时刻表）：
  - `id` (`ScheduleID`)：时刻表唯一标识。
  - `records` (`std::vector<ScheduleRecord>`)：与 `TrainRoute.occurrences` 顺序一致的时刻记录列表。

### 4. `Train`（独立列车）
不与某条 `Line` 永久绑定，支持跨线运行与自定义路径。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `TrainID` | 必填 | 列车全局唯一标识。 |
| `trainNumber` | `std::string` | 必填 | 车次号（如 `"G1"`、`"K102"`）。 |
| `trainName` | `std::string` | `""` | 列车名称（可选，如 `"西海 1 号"`）。 |
| `trainTypeId` | `TrainTypeID` | 必填 | 关联的列车种别 ID。 |
| `formation` | `std::string` | `""` | 可选编组/车辆备注（纯文本，如 `"8辆"`，替代原 `Vehicle` 实体）。 |
| `route` | `TrainRoute` | 空路径 | 列车实际运行路径。 |
| `schedule` | `Schedule` | 空表 | 列车时刻表数据。 |
| `directionLabel` | `std::string` | `""` | 可选上下行展示标签（仅用于界面筛选或分组展示，不参与拓扑判断）。 |
| `isTemplateOnly` | `bool` | `false` | `true` 时仅作排图基底模板，不在运行图与车站时刻表中绘制，且不参与重复车次号或区间占用冲突告警。 |
| `baseTrainId` | `std::optional<TrainID>` | `nullopt` | 可选父/基底列车 ID，用于记录批量生成衍生关系并在车次树中折叠归组。 |
| `syncWithBase` | `bool` | `false` | `true` 时随基底列车修改停站或时刻表，通过命令系统自动按 `baseTimeOffsetSeconds` 同步更新时刻表（支持原子 Undo/Redo）。 |
| `baseTimeOffsetSeconds` | `int64_t` | `0` | 相对基底列车首站发车时刻的时间偏移（秒）。 |

> **多时刻表迁移预留说明**：当前 `route` 与 `schedule` 直接作为 `Train` 的内嵌成员，满足"一车一时刻表"的初期需求。若未来需要支持同一列车的多版本时刻表（如平日/周末/节假日班次），可将 `Schedule` 提升为独立实体，以 `TrainID` + 时刻表版本组合索引。当前阶段不需要实现，但在设计 `Schedule` 相关接口时应避免对"一个 Train 恰好有一个 Schedule"做硬性假设。

### 5. `TrainNumberRange`（自定义车次号段）
用于定义可复用的车次编号规范（如 `G1-G499 / 高铁`），支持新建列车或按时间段批量生成车次时自动扫描并分配尚未占用的车次号（`allocateUnusedTrainNumbers` 会按步长依次尝试区间内编号并跳过已被现有列车占用的车次号）。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `NumberRangeID` | 必填 | 号段全局唯一标识（新建工程内置默认预设 `nr_g` / `nr_d` / `nr_c`）。 |
| `label` | `std::string` | 必填 | 用途/类型描述（如 `"高铁"`、`"动车"`、`"城际"`）。 |
| `prefix` | `std::string` | `""` | 纯 ASCII 字母前缀（允许为空表示纯数字，如 `"G"`、`"D"`），保证号段格式为“字母前缀 + 结尾数字”。 |
| `startNumber` | `int` | `1` | 起始编号（非负整数）。 |
| `endNumber` | `int` | `499` | 结束编号（需满足 `endNumber >= startNumber`）。 |
| `step` | `int` | `1` | 扫描分配步长（需满足 `step >= 1`）。 |
| `zeroPadWidth` | `int` | `0` | 数字位宽补零位数（`0` 表示不补零；`> 0` 表示最小数字位宽）。 |
| `defaultTrainTypeId` | `std::optional<TrainTypeID>` | `nullopt` | 可选默认关联的列车种别 ID。 |

---

## 五、图形布局、运行图映射与工程结构

### 1. 多套独立布局文档（`NetworkLayout`）
同一个铁路网络可以拥有多套完全独立的图形布局（例如“全网总览图”、“主干线示意图”、“市区放大图”），修改某张图中的车站位置不会影响其他视图：

- **`NetworkLayout`**（单个线路图布局文档）：
  - `id` (`LayoutID`)、`name`（布局名称）
  - `layoutConfig`：画布默认范围、缩放比例、背景网格等视图配置
  - `stationLayouts` (`map<StationID, StationLayout>`)：保存车站场景坐标 `pos (x, y)`、标签偏移 `(dx, dy)`、显示状态 `visible`
  - `sectionLayouts` (`map<SectionID, SectionLayout>`)：保存**相对于区间端点的局部偏移控制点**（确保拖动车站时区间曲线自然跟随变形）、平行偏移、线型颜色与显示状态
  - `lineLayouts` (`map<LineID, LineLayout>`)：保存逻辑线路的显示颜色、线宽与显隐状态
  - `newEntityPolicy` (`NewEntityPolicy`)：新实体加入策略枚举：`AutoAdd`（新创建的车站/区间自动加入此布局并分配默认位置，适用于"全网总览"视图）、`ManualAdd`（新实体默认不出现在此布局中，用户需手动添加，适用于局部视图）。若未显式设置，默认行为为**仅在当前活动的 Layout 中自动添加新创建实体的视觉记录**，其余 Layout 不受影响。

### 2. 统一空间坐标体系与映射层
- **坐标体系规范**：
  1. **Scene Coordinates（场景坐标）**：`StationLayout.pos` 持久化在场景坐标系中。
  2. **View Coordinates（视图坐标）**：用户缩放、平移仅改变 `QGraphicsView` 的变换矩阵，绝不修改布局数据。
  3. **Local Coordinates（局部坐标）**：图元内部绘制使用局部坐标；区间控制点采用相对于起讫站点的局部偏移。
- **图形映射原则**：`QGraphicsScene` 中的 `StationGraphicsItem`、`SectionGraphicsItem`、`LineGraphicsItem` 各自持有对应的实体 ID，仅负责渲染与交互转发。拖动车站时生成 `MoveStationCommand` 修改 `StationLayout`，再通知对应视图更新。

### 3. `DiagramConfig` 与 `DiagramRouteMapping`（运行图展示与路径映射）
严格区分 **`TrainRoute`（列车实际经过什么地方）** 与 **`DiagramRoute`（运行图以什么路径作为展示轴）**。

- **`DiagramConfig`**（单个运行图视图配置）：
  - `id` (`DiagramID`)、`name`（运行图名称）
  - `diagramRoute`：运行图横轴（或站序轴）所使用的展示路径（有序 `RouteOccurrence` 列表与 `SectionID` 列表）
  - `timeRange` & `viewState`：时间轴起止范围、缩放比例与滚动状态
- **`DiagramRouteMapping`**（路径映射结构，P0 预留边界）：
  - 负责将每趟列车 `TrainRoute` 中的 `RouteOccurrence` 映射到当前 `DiagramRoute` 的站序位置上，用于处理跳站、跨线运行以及同一车站在运行图中出现多次的精确对齐。

### 4. `ProjectDocument`（工程文件顶层结构）
```text
ProjectDocument
├── schemaVersion        (文件格式版本号)
├── railwayNetwork       (唯一权威拓扑：Station / Section / SectionNet / Line / StationLevelConfig)
├── trainTypes           (列车种别集合)
├── trains               (列车及时刻表集合)
├── networkLayouts       (多套独立线路图布局：Layout_Overview, Layout_MainLine, ...)
├── diagramConfigs       (多套独立运行图配置：Diagram_01, Diagram_02, ...)
└── trainNumberRanges    (自定义列车车次号段集合：map<NumberRangeID, TrainNumberRange>)
```

---

## 六、Application Layer：命令系统与变更通知

### 1. 统一命令系统（`EditorCommand`）
所有对核心数据或布局数据的修改（创建/删除车站、移动车站、调整区间归属、修改时刻等）统一通过基于命令模式（如 `QUndoStack` / `EditorCommand`）的操作封装，**保证鼠标拖拽与属性面板修改共用同一套逻辑**，并天然支持 Undo/Redo 与工程脏状态（Dirty Flag）追踪：
- `CreateStationCommand` / `DeleteStationCommand` / `MoveStationCommand`
- `CreateSectionCommand` / `ChangeSectionNetCommand` / `MoveControlPointCommand`
- `ModifyScheduleCommand` / `InitializeScheduleCommand` / `ShiftScheduleCommand` / `FillInterpolationCommand` / `CalibrateRunTimeCommand` / `EditLineCommand`
- `SetTrainTemplateOptionsCommand` / `CreateTrainNumberRangeCommand` / `ModifyTrainNumberRangeCommand` / `DeleteTrainNumberRangeCommand` / `buildBatchGenerateByTimeRangeCommand`（支持基于起止时间与间隔批量生成子车次，并在修改基底列车时刻/停站时通过上述时刻命令自动同步全部 `syncWithBase` 子车次，单次 Undo 可原子还原基底与派生子车次）
- `MacroCommand`（复合命令）：包含一组有序子命令，作为**单个原子操作**推入 `QUndoStack`。Execute 时正序执行所有子命令，Undo 时逆序撤回。用于封装级联操作（如删除车站时需同步删除关联区间、清理 Line 引用、移除 Layout 记录和相关 ScheduleRecord）和批量操作（如多选车站后批量移动、批量删除或按时间段批量生成子车次），确保用户单次 Undo 即可完整回退。

### 2. 数据变更通知机制（`DataChangedEvent`）
命令执行或撤销后，由 Application Layer 发出结构化的变更事件，各独立视图（线路图、运行图、车站时刻表）按需局部刷新，避免全量重绘。事件采用**中等粒度**设计，携带实体类型、变更类型与实体 ID，不携带字段级 diff：

```cpp
struct DataChangedEvent {
    enum class EntityType {
        Station,
        StationLevelConfig,
        Section,
        SectionNet,
        Line,
        TrainType,
        Train,
        Schedule,
        Layout,
        DiagramConfig,
        TrainNumberRange
    };
    enum class ChangeType { Created, Modified, Deleted };
    EntityType entity;
    ChangeType change;
    std::string entityId;  // 受影响实体的 ID
};
```

视图收到事件后，根据 `entityId` 仅刷新受影响的图形对象或数据区域。核心数据层保持纯 C++ 事件定义，由 `QtSessionBridge` 转发为 Qt Signal 通知各视图。

### 3. 绘图数据准备层（`ViewModel / DisplayData`）
在 `Visualization` / `Logic` 层中，Renderer 不直接拼接 `Train`、`TrainType`、`TrainRoute`、`Schedule` 与 `DiagramRouteMapping` 的原始数据，而是由 `DiagramService` 与 `ViewModel`（运行时非持久化结构：`DiagramAxis`、`DiagramDisplayData`、`TrainSchedulePlan`、`StationStopRule`）提前整理好站序坐标、运行线分段、停站状态与冲突标记，交由 `Renderer` 纯粹绘制，便于后续支持 SVG/PDF/图片导出；同时 `DiagramDisplayData` 与 `StationTimetableService` 会自动过滤 `Train::isTemplateOnly == true` 的仅模板车次。

ViewModel 采用**脏标记 + 按需重建**的刷新策略：
- ViewModel 监听 `DataChangedEvent`，收到事件后仅将受影响的部分标记为 dirty（如某趟列车的 `TrainDiagramDisplayData`），不立即重建。
- 下次绘制请求到达时，仅重建 dirty 部分的 DisplayData，未标记的部分直接复用缓存。
- 这比全量重建高效（大量列车时避免不必要的重算），又比完整的增量更新机制简单易维护。

### 4. 统一错误传播机制（`OperationResult`）
各层（校验、持久化、命令执行、业务逻辑）的可失败操作统一返回结构化结果，而非依赖异常或静默失败：

```cpp
template<typename T>
struct OperationResult {
    bool success;
    T value;                    // 成功时的返回值
    std::string errorCode;      // 失败时的错误码（如 "SECTION_LIMIT_EXCEEDED"）
    std::string errorMessage;   // 可读的错误描述
};
```

- `PathFinder` 找不到路径 → 返回 `OperationResult` 附带失败原因（如"起终点不连通"），而非返回空结果或抛异常。
- `CreateSectionCommand` 违反 `isDoubleLine` 约束 → 命令拒绝执行并返回错误原因，Application Layer 负责将 `errorMessage` 转化为用户可理解的 UI 提示（状态栏消息、弹窗或行内标注）。
- `ProjectParser` 加载到损坏数据 → 返回部分加载结果与错误列表，由 UI 层决定是否继续。

---

## 七、Validation：分级校验与结果结构

校验模块返回结构化的 **`ValidationResult`**（包含 `severity` 级别、关联实体 ID 列表、错误码与可读描述），以便 GUI 直接高亮定位出错对象。校验分为四个级别：

| 校验级别 | 触发时机 | 典型校验内容 |
| :--- | :--- | :--- |
| **基础校验 (Basic)** | 每次字段/命令修改 | ID 非空、`Station.level` 在 `0–10` 之间、`ServiceTime` 非负、`Duration` 非负、`TrainType` 两层继承无环且子种别不可再被继承、`TrainNumberRange` 校验（ID 非空且与键一致、`prefix` 仅含 ASCII 字母、`startNumber >= 0`、`endNumber >= startNumber`、`step >= 1`）。 |
| **结构校验 (Structural)** | 实体增删或拓扑修改后 | `Section` 端点存在；`Line.sectionIds` 与相邻车站匹配且符合方向；`SectionNet` 满足 `isDoubleLine` 单/复线站间物理方向合法组合（单线 ≤1 条；复线 0/1 任意或 2 条对向单行、禁止 ≥3 条）；`ScheduleRecord.occurrenceId` 存在于 `TrainRoute` 且符合 `StopType` 到发时间语义。 |
| **全局校验 (Global)** | 保存、导入、手动全局检查 | 所有外键引用完整；检测孤立车站或未连接区间（作为提示而非阻断编辑）。 |
| **业务警告 (BusinessWarning)** | 用户主动检查或排图分析 | 单线区段相向占用冲突、同向追踪间隔不足（`minHeadway`）、不合理停站或跨站倒流时刻；标记 `Train::isTemplateOnly == true` 的基底模板车次自动排除在重复车次号（`DUPLICATE_TRAIN_NUMBER`）与区间冲突告警之外。 |

---

## 八、Data Persistence：文件读写与事务规范

1. **纯 C++ JSON 序列化**：使用独立的 `ProjectParser` 与 `ProjectWriter` 处理 `ProjectDocument`，包含 `schemaVersion` 字段与向后兼容迁移入口（`Migration`）。在 `schemaVersion = 1` 中，针对扩展字段（如 `TrainRoute.anchorOccurrenceIds`、`Train.{isTemplateOnly, baseTrainId, syncWithBase, baseTimeOffsetSeconds}` 以及顶层 `trainNumberRanges` 集合）在旧存档缺省时自动安全回退默认值（如 `false`/`nullopt`/`0`/空集合），确保旧工程文件向后兼容。
2. **原子保存与自动备份**：写入时先写临时文件并校验完整后再原子替换目标文件，同时保留上一份成功保存的备份文件，防止异常退出损坏工程。
3. **事务性导入（如 OCR 时刻表导入）**：OCR 识别结果仅生成临时的 `Schedule` / 匹配预览数据，经过用户人工校验并确认后，再通过统一命令一次性写入正式 `ProjectDocument`，严禁识别过程直接篡改现有铁路网络。
4. **自动恢复（Auto-Recovery）**：程序运行期间周期性（默认间隔可配置，建议 2–5 分钟）将当前 `ProjectDocument` 的完整快照写入独立的恢复文件（如 `<项目名>.rwrecovery`）。程序正常退出或用户手动保存后自动删除恢复文件；程序启动时检测到恢复文件存在则提示用户选择恢复或丢弃。恢复文件与正式工程文件使用相同的 JSON 格式，无需额外的序列化路径。
5. **大工程分片存储预留**：当前阶段使用单一 JSON 文件存储整个 `ProjectDocument`。当工程规模增长到数百车站、上千列车时，可考虑将 `trains`、`networkLayouts` 等大体积子集拆分为独立的子文件，由主文件通过相对路径引用。此扩展不影响当前实现，仅需在 `schemaVersion` 迁移框架中预留对"单文件 → 多文件"结构变更的兼容处理入口。
