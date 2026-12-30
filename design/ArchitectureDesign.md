# TopoDia 核心架构与数据模型设计文档

本文对应 `beta-1.1.0-pre14` 的双版本工作区实现。功能与版本变更见 [更新记录](../version/version.md)。

**当前边界**　导入准备已在后台运行，活动工程提交及 MCP 请求处理仍在主线程。命令可作为一条历史记录撤销，失败时能否完整恢复取决于具体路径。下文标注 S1、S2 的风险尚未修复，P2-3 后台请求和阶段 7 通用未知字段设计尚未实施。

---

## 一、总体分层架构

系统采用 **`src/`（Free 核心）+ `support/`（Support 扩展）** 单向物理隔离与严格分层设计（见 [CMakeLists.txt](../CMakeLists.txt) 与 [support/CMakeLists.txt](../support/CMakeLists.txt)）。核心数据、业务逻辑、会话命令与 NIMBY 存档导入/同步/写回层（含 `support/logic` 与 `support/import`）均为零 Qt 依赖的纯 C++17 静态库；`src/` 严禁反向依赖 `support/`，删掉 `support/` 或关闭 `-DTOPODIA_ENABLE_SUPPORT=OFF` 仍可独立编译完整 Free 版：

```text
+-----------------------------------------------------------------------------+
|  Free GUI Layer (topodia_gui)            |  Support GUI (topodia_support_gui)|
|  Qt6 Widgets · 双工作台 · 站内股道平面图  |  单向注册 SupportExtension 插槽   |
|  股道选择器 · 信号场编辑器 · 四步导入向导  |  站台外观 · 交会/消解/改号/同步写回|
+-----------------------------------------------------------------------------+
      |  触发 EditorCommand / MacroCommand                |
      v                                                   v
+-----------------------------------------+   +-------------------------------+
|   Application Layer (topodia_app)       |   | Support Import (零 Qt)        |
|  纯 C++17（零 Qt）：                     |   | NimbySaveSyncDiff             |
|  ProjectSession · Commands              |   | NimbySaveTimetableWriter      |
|  TrainCommands · LayoutFormatter        |   +-------------------------------+
+-----------------------------------------+               |
      |                       |                           |
      |                       v                           v
      |         +---------------------------------------------+
      |         |    Free Import Layer (topodia_import)       |
      |         |  纯 C++17（零 Qt，动态加载 libzstd.dll）：    |
      |         |  NimbyZstdCodec · NimbyTopoDiaTagRules      |
      |         |  NimbySaveStationImporter (含真实站场构建)   |
      |         |  NimbySaveTimetableImporter · RouteRemapper |
      |         +---------------------------------------------+
      v                       |
+-----------------------------------------------------------------------------+
|  Free Logic (topodia_logic, 零 Qt)       |  Support Logic (零 Qt)           |
|  PathFinder · RouteService · TimeUtils   |  MeetingAnalyzer                 |
|  TimetableService · StationTrackQuery    |  AssistScheduler                 |
|  DiagramService · RunTimeCalibrator      |                                  |
|  ConflictChecker (按独立股道判重)         |                                  |
+-----------------------------------------------------------------------------+
                                       |
                                       v
+-----------------------------------------------------------------------------+
|                  Core Data / Validation / Persistence (topodia_core)        |
|  纯 C++17（零 Qt，无外部三方库）：                                           |
|  Data (RailwayNetwork, Station::yard, platformAppearances, Train, ...)      |
|  Validation (ProjectValidator 四级校验) · Json (topodia::json::JsonValue)    |
|  Persistence (ProjectParser, ProjectWriter, 工程保存与双版本无损透传)        |
+-----------------------------------------------------------------------------+
```

### 核心架构边界约束
1. **双线物理隔离与零 Qt 红线**：整个 `src/` 严禁 `#include "support/..."`，且 `src/{core,logic,app,import}` 与 `support/{logic,import}` 严禁 `#include <Q...>`；`topodia_core` 不依赖任何外部库，使用自研轻量 [Json.h](../src/core/Json.h)（`topodia::json::JsonValue`，区分 `int64_t` 与 `double`），使纯核心与导入测试脱离 Qt 独立运行。
2. **双版本无损互通与视觉区分**：Free 版与 Support 版共享 `.tdproj` 格式，Support 扩展字段（如 `Station::platformAppearances`）由 `src/core/Persistence.cpp` 在 Free 版中无损透传写回；双模式构建支持 `TopoDia.exe`（Support，白底彩标 `assets/topodia.ico`）与 `TopoDiaFree.exe`（Free，黑底白图 `assets/topodia-free.ico`）并行产出，运行时 `IconFactory::makeAppIcon(AppIconVariant::Auto)` 按 `isSupportEditionEnabled()` 自动切换变体。
3. **NIMBY 存档直读运行时隔离**：`topodia_import` 通过 `LoadLibraryW` / `dlopen` 按需动态加载 `libzstd.dll` 解压 `.nimbyrails5`，不引入构建期三方二进制库链接；`support/import/` 同步与写回模块复用此零 Qt 边界。
4. **拓扑与布局严格分离**：坐标、路径锚点（`waypoints`）、颜色、标签偏移与锁定状态等视觉信息保存在独立的多套 `NetworkLayout` 中，不写入 `Station` 或 `Section`。
5. **单一权威来源**：
   - `RailwayNetwork` 是拓扑连接关系的唯一权威（运行时邻接表仅为派生缓存）；配置了 `Station::yard` 的普通车站以站内股道与咽喉连线作为进路唯一权威。
   - `Section.sectionNetId` 是区间归属的唯一权威（不在 `SectionNet` 中持久化第二份成员列表）。
   - `QGraphicsItem` 仅持有对应实体的 ID 并反映 `NetworkLayout` / `ProjectDocument`，绝不将 `QGraphicsItem::pos()` 作为唯一数据源。
6. **独立编辑上下文**：线路图编辑器（`NetworkScene` / `NetworkView`）与排图运行图工作台（`SchedulingWorkbench` / `DiagramCanvasWidget`）各自拥有独立的交互与坐标计算逻辑，仅共用 `QtSessionBridge`、`ProjectSession`、`EditorCommand` 与核心数据模型。
7. **Free / Support 双版本物理隔离（`src/` 与 `support/`）**：
   - `src/` 仅承载 Free 核心与极简公共扩展接口，严禁反向 `#include "support/..."`；删掉 `support/` 目录或关闭 `TOPODIA_ENABLE_SUPPORT` 仍可独立编译完整 Free 版。
   - `support/` 内部同样遵守 `support/logic/`、`support/import/` 零 Qt 依赖红线，仅 `support/gui/` 依赖 Qt6 Widgets，并通过统一扩展注册点接入主程序。
   - 双版本 `.tdproj` 保持 100% 格式互通（Free 版对 Support 扩展字段做到无损透传保存，不丢数据、不报错）。
   - 模板车次与派生同步体系（`Train::isTemplateOnly` / `baseTrainId` / `syncWithBase`）完整归属 **Support 版**（含 NIMBY 导入生成模板与同步链、批量派生同步、车次面板「折派生」与模板管理 UI）；**Free 版** 在 NIMBY 单向导入与批量生成车次时均直接产出完全独立的完整车次，界面不暴露任何模板创建/管理入口，仅在 `src/core/` 持久化层对 Support 工程的模板字段做到无损透传读写。

---

## 二、Core Data：通用基础约定

所有基础类型定义于 [Data.h](../src/core/Data.h)（`namespace topodia::core`）：

| 约定项 | 设计方案 | 作用与原因 |
| :--- | :--- | :--- |
| **实体 ID** | 唯一标识符（`StationID` / `StationLayerID` / `StationTrackID` / `StationPlatformID` / `SectionID` / `SectionNetID` / `LineID` / `TrainTypeID` / `TrainID` / `OccurrenceID` / `ScheduleID` / `LayoutID` / `DiagramID` / `NumberRangeID`，均基于 `std::string`） | 所有实体通过 ID 建立关联，避免因创建顺序或数组下标变化导致引用失效，且便于工程合并与导入。 |
| **绝对时刻 (`ServiceTime`)** | **使用 `int64_t` 秒数**（以运营日 `00:00:00` 为基准，允许 `>= 86400` 即 `24:00` 之后） | 表示运营日内的时间点（如到达、出发、通过时刻）。避免使用会按 24 小时回绕的 `QTime`，原生支持跨午夜运行列车，显示时由 `TimeFormatter` 格式化为 `HH:mm` / `HH:mm:ss` 或 `HH:mm(+1)`。 |
| **持续时间 (`Duration`)** | **使用 `int64_t` 非负秒数** | 表示时间长度（如 `Section.baseRunTime`、`Section.minHeadway`、停站时间）。与 `ServiceTime` 类型隔离，防止误将时间长度当作时钟时刻格式化或将两个时刻相加。 |
| **空时间/缺失状态** | 使用 `std::optional<ServiceTime>` / `std::optional<Duration>` | 明确区分“始发无到达时间 / 终到无出发时间 / 未设置”与 `00:00:00` 或 `0` 秒。 |

---

## 三、Core Data：路网拓扑域

### 1. `Station`（车站、信号场与列车所统一节点）
表示铁路网络中的一个普通车站、独立信号场或列车所（车辆段）节点，**只描述节点自身属性与进路规则，不保存坐标与全局线路顺序**。通过正交字段 `kind`、`yard` 与 `forbiddenTransitions`，使“普通车站”“独立信号场”“列车所”彻底复用同一拓扑容器、寻路引擎与股道/咽喉编辑器：

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `StationID` | 必填 | 车站/信号场/列车所全局唯一标识。 |
| `name` | `std::string` | 必填 | 节点正式名称（如 `"北京南"`、`"上町信号场"` 或 `"南车辆段"`）。 |
| `shortName` | `std::string` | `""` | 简称或副站名（可选），用于运行图紧凑标注、车站时刻表与 NIMBY 别名拆分。 |
| `level` | `int` | `0` | **车站等级（范围 `0–10`）**。`0` 为最低等级，供渲染分级与 `ByStationLevel` 停站预设使用（信号场与列车所不参与客运等级停站）。 |
| `notes` | `std::string` | `""` | 备注信息（可选）。 |
| `kind` | `StationKind` | `Station` | `StationKind::Station`（普通车站，可客运停站/始发/终到/折返且可开站内进路）、`StationKind::SignalBox`（独立信号场/线路所，禁止停站与作为列车首末站）或 `StationKind::Depot`（列车所/车辆段，简称 `[库]`，可作起终点与存车/折返作业停车，默认禁止无关列车自动穿行，配置 `canPassThrough` 通过线后放行穿行）。 |
| `forbiddenTransitions` | `std::vector<SectionTransition>` | `{}` | 有向区间对 `(fromSectionId -> toSectionId)` 禁行黑名单（空表示全部合法区间对放行；供独立信号场与未配置站内股道的轻量节点使用）。 |
| `yard` | `StationYardLayout` | 空 | 普通车站与列车所多层次站内股道与咽喉连线模型（Free 核心）：包含 `layers`（`StationTrackLayer`）、`tracks`（`StationTrack`，含多用途复合能力 `canStopPassenger` / `canPassThrough` / `canTurnback` / `canStoreTrain`，列车所新建股道默认 `{false, false, true, true}` 存车+折返）、`attachments`（外部区间归属层次与左右 A/B 咽喉侧）及 `links`（端口↔股道咽喉连线）。非空时作为进路连通性唯一权威；由 `hasStationYard()`/`hasInterlockingRules()` 统一暴露（空列车所 `hasInterlockingRules()` 同样返回 `true`）。 |
| `platformAppearances` | `std::vector<StationPlatformAppearance>` | `{}` | 岛式/侧式/港湾式站台外观与编组展示数据（仅 Support GUI 编辑，Free 持久化无损透传，绝不参与路径寻路或股道占用算法）。 |
| `depotDataJson` | `std::optional<std::string>` | `nullopt` | 面向公测后车底交路运用的轻量可选 JSON 对象透传槽（`.tdproj` 中对应 `"depotData"`，空时不写出，读取时原样保留）。 |

### 2. `StationLevelConfig`（车站等级名称配置）
项目级配置对象（**不存储在单个 `Station` 内**），负责将 `0–10` 的数字等级映射为可读规模名称，确保全网展示统一。

| 字段名 | 类型 | 作用说明 |
| :--- | :--- | :--- |
| `levelNames` | `std::array<std::string, 11>` | 索引 `0–10` 对应的规模名称。系统内置默认映射（`0:"极小"`、`1:"微"`、`2:"较小"`、`3:"小"`、`4:"中下"`、`5:"中等"`、`6:"中上"`、`7:"较大"`、`8:"大"`、`9:"特大"`、`10:"枢纽"`），允许用户自定义修改。 |

### 3. `Section`（物理区间）
表示两个车站之间的一条独立物理区间资源（类似站间的一条“股道/通道”）。同一对车站之间允许存在多条 `Section`。

> **轻量化简化说明**：已移除独立的 `routeCost` 寻路偏好字段与物理米数；`PathFinder` **不依赖任何时间或长度权重**，直接基于线路网络拓扑（最少区间数 / 等权最短路径）计算最短路径。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `SectionID` | 必填 | 区间全局唯一标识。 |
| `name` | `std::string` | `""` | 区间名称或股道标识（如 `"上行正线"`、`"快线"`），用于同站间多区间辨识，可为空。 |
| `startStationId` | `StationID` | 必填 | 区间起始端点车站 ID。 |
| `endStationId` | `StationID` | 必填 | 区间结束端点车站 ID。 |
| `baseRunTime` | `std::optional<Duration>` | `nullopt` | **基准运行时间（持续时间，秒）**：用于 `DiagramService`（按比例分配运行图站间距、排图计划推算时刻及未填时刻 `Pass` 站线性插值），并可由 `RunTimeCalibrator` 根据既有列车实测运行时分（中位数/最小值）显式校准；不参与 `PathFinder` 寻路。 |
| `direction` | `SectionDirection` | `Bidirectional` | 通行方向限制枚举：`Bidirectional`（双向）、`ForwardOnly`（仅 `start -> end`）、`BackwardOnly`（仅 `end -> start`）。 |
| `sectionNetId` | `SectionNetID` | 必填 | **区间归属的唯一权威字段**：指向所属的 `SectionNet` ID（一个 `Section` 只能归属一个 `SectionNet`）。 |
| `minHeadway` | `std::optional<Duration>` | `nullopt` | 最小追踪间隔（秒，可选），供 `ProjectValidator::validateBusinessWarnings` 与 `ConflictChecker` 进行同向追踪间隔检测。 |

### 4. `SectionNet`（区间逻辑管理集合）
用于对物理区间进行逻辑分组与路网筛选（如区分“默认路网”、“快线网”、“货运外绕线”），**不承担全局路径顺序职责，不持久化重复的 `sectionIds` 列表**。

> **初始化与默认模式**：新建工程时系统默认创建一个 **`DefaultNet`**（`id = "default"`, `isDefault = true`），且**默认开启复线模式（`isDoubleLine = true`）**。首次在两站之间新建区间时，无论是建双向单线还是建对向双线，都可以直接放入 `DefaultNet` 中，避免语义混乱。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `SectionNetID` | 必填 | 集合唯一标识。 |
| `name` | `std::string` | 必填 | 集合名称（默认集合为 `"DefaultNet"`，用户可新建自定义名称）。 |
| `isDoubleLine` | `bool` | `true` | **单/复线模式标识**：`false` 表示单线网，`true` 表示复线网。 |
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

> **后续扩展预留**：当前 `isDoubleLine` 作为 `SectionNet` 级别的全局属性，通过 `RailwayNetwork::validateSectionPlacementInNet` 统一校验。若未来需要支持同一集合内混合单复线的过渡段，可将单/复线属性下沉到站对级别而不破坏外部接口。

### 5. `Line`（逻辑线路）
表示一条有序的逻辑铁路线路，承担“组织车站与区间顺序”的职责。

| 字段名 | 类型 | 作用说明 |
| :--- | :--- | :--- |
| `id` | `LineID` | 逻辑线路唯一标识。 |
| `name` | `std::string` | 线路名称（如 `"京沪线"`）。 |
| `stationIds` | `std::vector<StationID>` | 有序车站 ID 列表（长度为 `N`）。 |
| `sectionIds` | `std::vector<SectionID>` | 与相邻车站严格对应的有序区间 ID 列表（当 `N >= 2` 时长度必须为 `N - 1`）。显式指定在多复线情况下该线路实际走哪一条 `Section`。 |
| `parentLineId` | `std::optional<LineID>` | 可选父线路 ID，用于将支线在界面上归组到主线下管理，同时保持每条 `Line` 本身仍是线性有序结构。 |

### 6. `RailwayNetwork`（顶层路网容器与统一查询接口）
整个铁路基础数据的唯一权威容器。内部维护**运行时派生索引**（`stationAdjacency_` 邻接表及 `netSectionsIndex_` 反向索引，不持久化，随增删改与 `rebuildIndices()` 同步更新），并对外提供统一查询接口：

- **数据存储**：`stations`、`sections`、`sectionNets`、`lines`、`stationLevelConfig`。
- **统一拓扑与进路查询接口**：
  - `getStation(StationID)` / `getSection(SectionID)` / `getSectionNet(SectionNetID)` / `getLine(LineID)`
  - `getConnectedSections(StationID)`：获取与指定车站相连的所有区间
  - `getAdjacentStations(StationID)`：获取相邻车站列表
  - `getSectionsBetween(StationID a, StationID b)`：获取两站之间的所有平行区间
  - `getSectionsInNet(SectionNetID)`：通过派生索引快速获取某逻辑集合下的所有区间
  - `validateSectionPlacementInNet(const Section& candidate, const SectionID* excludeSectionId)`：基于局部邻接 `getSectionsBetween` 执行 `O(deg)` 单复线物理方向放置规则校验（避免全网扫描）
  - `canSectionEnterStation(const Section& sec, const StationID& stationId)` / `canSectionLeaveStation(const Section& sec, const StationID& stationId)`：校验区间的物理单/双向通行端点匹配
  - `allowSignalBoxTurnback()` / `setAllowSignalBoxTurnback(bool)`：控制独立信号场（`StationKind::SignalBox`）是否允许折返，由工程级 `ProjectEditorDefaults::allowSignalBoxTurnback`（默认 `false`）同步驱动。
  - `getReachableTracks(const StationID& nodeId, const std::optional<SectionID>& inSecId, const std::optional<SectionID>& outSecId, bool requirePassengerStop, bool requirePassThrough, bool ignoreDirection, bool allowCrossNeighborTurnback = true)`：基于已配置站内股道与左右咽喉连线，综合方向限制、尽头封死端、同侧折返能力（区分同邻站折返与同侧不同邻站换端折返）与办客/正线能力过滤，按 `(layerOrder, trackOrder)` 返回合法可达股道列表。
  - `isNodeTransitionAllowed(const StationID& nodeId, const SectionID& inSecId, const SectionID& outSecId, NodeTransitionPurpose purpose, bool ignoreDirection)`（保留 `bool allowSameSectionTurnback` 兼容重载）：按 `NodeTransitionPurpose`（`AutoTransit` / `ExplicitPass` / `ExplicitTurnback`）统一判定节点进路——校验入/出方向、拦截非显式折返的同轨折返、在 `allowSignalBoxTurnback == false` 时默认禁止独立信号场的同轨及复线同邻站原路折返；对 `StationKind::Depot` 在 `AutoTransit` 下默认禁止穿行（空库直接拒绝，已配置站场仅当存在同一条连通对向咽喉的 `canPassThrough` 通过线时放行），在 `ExplicitPass`/`ExplicitTurnback` 下按物理连通与折返能力放行，并由 `deduceRouteNodeTransitionPurpose` 结合 `TrainRoute::anchorOccurrenceIds` 统一寻路、校验与六方向类型互转口径；配套 `isTrackCapabilityCompatibleForStop` 区分普通车站客运停车（要求 `canStopPassenger`）与列车所作业停车（允许存车/折返/办客股道）。

---

## 四、Core Data：列车与时刻域

> **架构精简说明**：已移除 `Vehicle` 实体及车辆性能/动力学相关数据，轻量化聚焦于列车种别、路径与时刻表呈现；编组信息作为 `Train.formation` 上的可选纯文本备注。

### 1. `TrainType`（列车种别）
管理列车等级、时刻表简称与两层分类继承关系。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `TrainTypeID` | 必填 | 种别唯一标识。 |
| `name` | `std::string` | 必填 | 完整种别名称（如 `"特急"`、`"特急西海"`、`"各停"`）。 |
| `diaName` | `std::string` | `""` | **时刻表简称**（如 `"特"`、`"西海"`、`"普"`），用于在运行图与车站时刻表中简洁展示。 |
| `parentTypeId` | `std::optional<TrainTypeID>` | `nullopt` | **父种别 ID**。用于分层管理（如 `"特急西海"` 的父种别为 `"特急"`）。严格限制为**最多两层**：拥有 `parentTypeId` 的种别不能再作为其他种别的父种别。 |
| `level` | `int` | `0` | **种别等级**（如 `各停=0`, `快速=3`, `特急=6`）。若存在 `parentTypeId`，`ProjectDocument::getEffectiveTrainTypeLevel()` 以父种别为准。 |
| `defaultStopLevel` | `int` | `0` | 自动排图时的默认停站车站等级阈值：供 `TimetableService::initializeSchedule(..., ByStationLevel)` 与 `DiagramService::applyStopPresetToPlan` 判定 `Station.level >= defaultStopLevel` 停站、其余通过。 |
| `runTimeFactor` | `double` | `1.0` | 运行时间缩放系数（需 `> 0`）：供 `DiagramService::generateScheduleFromPlan` 结合 `Section.baseRunTime` 推算不同等级车种的区间运行时间。 |
| `color` | `std::string` | `"#000000"` | 运行图默认显示颜色（支持子种别继承或覆盖）。 |
| `lineStyle` | `LineStyleEnum` | `Solid` | 运行线型（`Solid` / `Dashed` / `Dotted` / `DashDot`）。 |

### 2. `RouteOccurrence` 与 `TrainRoute`（列车实际运行路径）
用于精确表达环线、折返、三角线等**同一车站被多次经过**的路径。

- **`RouteOccurrence`**（单次过站节点）：
  - `occurrenceId` (`OccurrenceID`)：本次访问在路径中的唯一标识。
  - `stationId` (`StationID`)：对应的车站 ID。

> **`occurrenceId` 生成与稳定性约定**：
> - 采用工程会话递增且**从不复用**的稳定 ID（`ProjectSession::generateId` 等），保证在工程生命周期内全局唯一。
> - 路径编辑（插入、删除中间站点）时，**未受影响的站点保持原 `occurrenceId` 不变**（通过 `RouteService::diffAndAlignRoute` / `reconcileSchedule` 对齐），仅为新增站点分配新 ID。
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
| `departureTime` | `std::optional<ServiceTime>` | 出发/通过时刻（秒，可为空）。 |
| `stopType` | `StopType` | 停站状态枚举：`Stop`（停车）、`Pass`（通过）、`None`（无对应时刻）。 |
| `platform` | `std::string` | 停靠站台/股道文本（可选，如 `"1"`、`"3B"`，兼容旧工程与纯文本展示）。 |
| `trackId` | `std::optional<StationTrackID>` | 可选精确站内股道引用（绑定 `Station::yard.tracks`，与推算规则 `StationStopRule::trackId` 及 `UpdateStationYardCommand` 删除改派联动）。 |

> **`StopType` 与到发时刻的明确语义约定**（已在 [Validation.cpp](../src/core/Validation.cpp) 与 [DiagramService.cpp](../src/logic/DiagramService.cpp) 中实现）：
> - **始发站 (`Stop`)**：`arrivalTime` 为空，`departureTime` 有值。
> - **中间停车站 (`Stop`)**：`arrivalTime` 有值，`departureTime` 有值（允许相等表示零秒技术停车，要求 `arrivalTime <= departureTime`）。
> - **通过站 (`Pass`)**（同时兼容以下两种状态）：
>   1. **记录通过时刻**：仅 `departureTime` 有值，`arrivalTime` 必须为空（若 `arrivalTime` 非空则触发 `PASS_HAS_ARRIVAL_TIME` 结构错误）；
>   2. **未填时刻通过**：`arrivalTime` 与 `departureTime` 均为空（常见于 `ByStationLevel` 骨架或快速排图），由 `DiagramService::buildDisplayData` 与 `ConflictChecker::extractTrainTraversals` 在前后有效时刻锚点之间，按区间 `baseRunTime` 权重（无则按回退时长或等距）**运行时线性插值**绘制连续运行线并检测冲突，既不修改原 `ScheduleRecord`，也不在时刻表矩阵中伪造打印数字。
> - **终到站 (`Stop`)**：`arrivalTime` 有值，`departureTime` 为空。
> - **无时刻 (`None`)**：`arrivalTime` 与 `departureTime` 均为空（携带时刻则触发 `STOP_TYPE_NONE_HAS_TIME`）。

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
| `syncWithBase` | `bool` | `false` | `true` 时随基底列车修改停站或时刻表，通过命令系统自动按 `baseTimeOffsetSeconds` 同步更新时刻表（支持单步 Undo/Redo）。 |
| `baseTimeOffsetSeconds` | `int64_t` | `0` | 相对基底列车首站发车时刻的时间偏移（秒）。 |
| `nimbySource` | `std::optional<NimbyTrainSourceMeta>` | `nullopt` | 可选 NIMBY Rails 存档溯源与写回基线元数据（Stage 8 M1 已实现；历史存档缺省安全回退 `nullopt`）。 |

- **`NimbyStopBaseline`**（单个锚点停站的导入基线快照）：`occurrenceId`、`stationId`、`rawStopIndex`（NIMBY `0x6` 原始停站下标，合成闭合末站为 `-1`）、`dwellSec`（基线停站秒数）、`runFromPrevSec`（自上一锚点至本站到达的基线纯行驶秒数）。
- **`NimbyTrainSourceMeta`**（列车溯源元数据）：`scheduleId`（路线模板 `0x6` ID）、`lineId`（逻辑线路 `0x4` ID）、`legIndex`（拓扑拆趟程序号）、`operatingGroupId`（排班组宿主 `0x6` ID）、`operatingEntryIndex`、`operatingStackedIndex`、`operatingOrderId`、`dispatchIndex`、`importedTemplateCycleSec`、`importedFirstDeparture`（`std::optional<ServiceTime>`）与 `importedStopBaselines`（`std::vector<NimbyStopBaseline>`）。

### 5. `TrainNumberRange`（多层级自定义车次号段）
用于定义支持多级嵌套的车次编号规范（例如顶层 `K1-K999 / 快速列车` 下设子号段 `K1-K199 / 快速`、`K200-K399 / 特快` 等任意深度层级），支持新建列车或按时间段批量生成车次时自动扫描并分配尚未占用的车次号（`allocateUnusedTrainNumbers` 会按步长依次尝试区间内编号并跳过已被现有列车占用的车次号）。`ProjectDocument` 提供 `getEffectiveNumberRangeTrainTypeId`（沿 `parentRangeId` 向上继承）、`getNumberRangeDepth`、`isNumberRangeDescendantOf` 与 `findMostSpecificNumberRange`（匹配最深且编号跨度最窄的号段）。

| 字段名 | 类型 | 默认值 | 作用说明 |
| :--- | :--- | :--- | :--- |
| `id` | `NumberRangeID` | 必填 | 号段全局唯一标识（新建工程内置默认预设 `nr_g` / `nr_d` / `nr_c`）。 |
| `parentRangeId` | `std::optional<NumberRangeID>` | `nullopt` | 可选父号段 ID（支持任意深度嵌套；子号段前缀须与父号段一致，起止范围须位于父号段区间内；删除父号段时直接子号段自动上提至祖父或顶层）。 |
| `label` | `std::string` | 必填 | 用途/类型描述（如 `"快速列车"`、`"快速"`、`"特快"`）。 |
| `prefix` | `std::string` | `""` | 纯 ASCII 字母前缀（允许为空表示纯数字，如 `"G"`、`"D"`、`"K"`），保证号段格式为“字母前缀 + 结尾数字”。 |
| `startNumber` | `int` | `1` | 起始编号（非负整数）。 |
| `endNumber` | `int` | `499` | 结束编号（需满足 `endNumber >= startNumber`）。 |
| `step` | `int` | `1` | 扫描分配步长（需满足 `step >= 1`）。 |
| `zeroPadWidth` | `int` | `0` | 数字位宽补零位数（`0` 表示不补零；`> 0` 表示最小数字位宽）。 |
| `defaultTrainTypeId` | `std::optional<TrainTypeID>` | `nullopt` | 可选默认关联的列车种别 ID；为 `nullopt` 时沿父号段链继承。 |

---

## 五、图形布局、运行图映射与工程结构

### 1. 多套独立布局文档（`NetworkLayout`）
同一个铁路网络可以拥有多套完全独立的图形布局（例如“全网总览图”、“主干线示意图”、“市区放大图”），修改某张图中的车站位置不会影响其他视图：

- **`NetworkLayout`**（单个线路图布局文档）：
  - `id` (`LayoutID`)、`name`（布局名称）
  - `layoutConfig`：画布默认范围（`minX/minY/maxX/maxY`）、`defaultZoom`、`showGrid`、`gridSize`、`snapToGrid`、`scrollX/scrollY`
  - `stationLayouts` (`unordered_map<StationID, StationLayout>`)：保存车站场景坐标 `pos (x, y)`、标签偏移 `labelOffset (dx, dy)`、显示状态 `visible` 与位置锁定标记 `locked`（禁止画布拖拽与批量排版移动）
  - `sectionLayouts` (`unordered_map<SectionID, SectionLayout>`)：保存场景绝对坐标路径锚点 `waypoints`（从起站到终站的有序折线锚点，空时为直线，非空时按平滑折线渲染，适用于任意线形绘制与 NIMBY 物理轨道线形还原；已彻底移除旧版贝塞尔曲线控制点）、`parallelOffset`、`color` 与 `visible`
  - `lineLayouts` (`unordered_map<LineID, LineLayout>`)：保存逻辑线路的显示颜色 `color`、线宽 `width`、显示开关 `visible` 与继承父线路标志色开关 `useParentColor`（设为 `true` 时保留自身 `color` 并通过 `ProjectDocument::getEffectiveLineColor` 沿 `parentLineId` 继承主线色，取消勾选即恢复先前颜色）
  - `newEntityPolicy` (`NewEntityPolicy`)：新实体加入策略枚举：`AutoAdd`（新创建的车站/区间自动加入此布局并分配默认位置）、`ManualAdd`（新实体默认不自动加入此布局）。默认策略仅主动维护当前活动布局及配置为 `AutoAdd` 的布局，其余局部视图不受影响。

### 2. 统一空间坐标体系与图元映射层
- **坐标体系规范**：
  1. **Scene Coordinates（场景坐标）**：`StationLayout.pos` 持久化在场景坐标系中。
  2. **View Coordinates（视图坐标）**：用户缩放、平移仅改变 `QGraphicsView`（`NetworkView`）的变换矩阵，绝不修改布局数据。
  3. **Local Coordinates（局部坐标）**：图元内部绘制使用局部坐标；区间平滑路径点 `waypoints` 与车站坐标均持久化在场景坐标系中。
- **实际图形图元映射（[GraphicsItems.h](../src/gui/GraphicsItems.h) 与 [RouteOverlay.h](../src/gui/RouteOverlay.h)）**：
  - `NetworkScene`（继承 `QGraphicsScene`）中的核心交互图元包括：**`StationGraphicsItem`**（含子图元 **`StationLabelItem`**，分离模型显隐 `modelVisible_` 与 LOD 休眠 `lodHidden_`，支持阻尼逆缩放自适应分级 LOD 并直接联动 `LodDisplayConfig` 在 `< midMaxZoom` / `< min(midMaxZoom, signalBoxMinZoom)` 时令普通小站 `T3_Regular` 与信号场 `T4_SignalBox` 彻底退出绘制、换乘聚类与标牌避让、且在选中/悬停/高亮时自动唤醒；横跨多条平行区间自动切换为垂直于通道方向的圆角长条矩形并在极小全览态回退圆点；近距普通车站与锚定圆角长条枢纽站采用纯视图层站外换乘无缝外切与浅灰白连体胶囊外框 `TransferClusterOverlayItem`（不篡改真实坐标）；含站名 Halo 描边、字体/度量缓存、偏移超阈值辅助引导线 `showLabelLeaderLines` 与屏幕空间网格防碰撞剔除）、**`SectionGraphicsItem`**（含底层白边伴生图元 `SectionCasingGraphicsItem`，通过 `RenderFilterCache::sectionRenderMeta` 自动将同网对向复线合为无中缝无箭头的单根大粗线、双向单线绘为细线、单向单线绘为细线并保留方向箭头，支持多条逻辑线路共线紧贴平行彩带、同站对多线网紧凑并排、跨不同站对长段重叠区间的纯视图层一致侧向自动平行避让与中途车站绕行 `avoidedVisualPoints`（大角度交叉不误推、不篡改原始路径点），以及底层白边与非连接立体交叉局部立交补丁层 `CrossingOverpassOverlayItem` 同步继承主/次区间选中与悬停光晕，复线选中不显示单向箭头）、**`ControlPointHandleItem`**（选中区间后显示的路径点 `Waypoint` 拖拽手柄）、**`LineBadgeGraphicsItem`**（按线路着色时的路旁线路名称标志牌，含视口裁剪、按倍率缓存 `positionedLineBadgeZoom_` 与紧包围盒屏幕空间网格避让），以及纯视觉路径叠加层 **`RouteOverlay`**（绘制列车运行路径、方向箭头与站序徽标，不修改模型）。
  - 渲染性能优化与多线网构筑机制：`NetworkScene::setRenderOptions` 与 `Layout` 修改均采用 `RenderFilterCache` 就地增量同步（避免全图销毁重建）；`SectionGraphicsItem` 通过单调 `geometryVersion_` 缓存自适应偏移路径（与 `SectionCasingGraphicsItem` 共享）与共线多色彩带路径，`CrossingOverpassOverlayItem` 开启 `ItemUsesExtendedStyleOption` 视口 `exposedRect` 裁剪、按补丁缓存裁剪子路径（`SnippetCache`）并按 `patchesBySection_` 执行区间级局部脏区刷新；`refreshTransfers` 与区间自适应边界检查分别按脏标记及 `lastTransferZoom_` / `lastSectionBoundsZoom_` 跳过无变化重算（`zoom >= 1.0` 时换乘簇与缩放无关、零重建）；`NetworkView` 采用 `SmartViewportUpdate` + `DontSavePainterState`、滚动条信号合并去重（`suppressScrollSignals_`），并在连续滚轮缩放期间启用 **100ms 交互防抖**（`interactiveZooming_` 期间暂缓全图重算、多色彩带重建与立交路径重裁，停稳后一次性精准补齐）及 **32ms 平移节流**。单选单个节点（且无主动线路/路网高亮）时，`NetworkScene` 按车站等级（`Lv.0–10` 对应 `2–8` 跳，独立信号场 `2` 跳且不耗普通站跳数）双向追踪合法方向与联锁可达区间，按跳数平滑衰减光晕高亮并温和柔化非可达区间。线路构筑（`BuildLine`）与延伸（`ExtendLine`）支持顶栏「线网」偏好切换（透传至 `PathFinder::RouteConstraints::preferredNets`，默认沿用前段/端点线网）、画布直接点选相邻平行轨段、沿 `SectionGraphicsItem::renderedPath()` 贴轨预览以及在 `FloatingPropertyDrawer` 中对已建线路单跳快速切换平行线网。
  - 配合可折叠离屏缓存 **`MinimapWidget`**（现代纯彩色线缩略图，支持 `waypoints` 折线投影与点击/拖拽视口定位）与独立 **`SignalBoxEditorDialog`**（TM:PE 风格咽喉进路编辑器）。
  - 逻辑线路 `Line` **不存在单独的 `LineGraphicsItem` 图元**，而是通过视图参数 `RenderOptions`（`ColoringMode::ByLine` / `BySectionNet` / `Uniform` 及 `highlightedLineId`）动态为各物理区间 `SectionGraphicsItem` 着色与高亮。
  - 拖动车站或路径点时，图元向 `NetworkScene` 转发回调并生成 `MoveStationCommand` / `ModifySectionLayoutCommand`（平行复线编辑路径点时通过 `MacroCommand` 联动同步）修改 `NetworkLayout`，再通过变更事件局部同步图元。

### 3. `DiagramConfig`、运行图坐标方向与运行时派生状态
严格区分 **`TrainRoute`（列车实际经过什么地方）** 与 **`DiagramRoute`（运行图以什么路径作为展示轴）**。

- **`DiagramConfig`**（持久化于工程文件的运行图视图配置）：
  - `id` (`DiagramID`)、`name`（运行图名称）
  - `diagramRoute`：运行图展示路径（有序 `occurrences` 列表与 `sectionIds` 列表）
  - `timeStart` / `timeEnd`（`ServiceTime`）：展示时间窗起止范围（默认 `0` ~ `86400`）
  - `viewState`（`DiagramViewState`）：保存 `zoomX`、`zoomY`、`scrollX`、`scrollY`
- **工作台实际坐标映射（[DiagramCanvasWidget.h](../src/gui/DiagramCanvasWidget.h) 与 [DiagramService.h](../src/logic/DiagramService.h)）**：
  - 运行图工作台采用 **横轴 X = 运营日时间（`ServiceTime`）、纵轴 Y = 站序路径（`diagramRoute` / `DiagramAxis`）**。
  - `DiagramViewState`（以及画布运行时缩放/平移、`DiagramRenderOptions`）仅表示视图展示状态，绝不污染路网拓扑与时刻数据。
- **运行时派生数据结构（非持久化运行时数据）**：
  - `DiagramService` 生成的 `DiagramAxis`、`DiagramDisplayData`、`DiagramStationRow`（含 `isSignalBox`）、`DiagramTrainRun`、`DiagramTrainSegment`、`AxisTimetableSpan`、`AxisTimetableColumn`、`TrainSchedulePlan`、`StationStopRule` 均为运行时派生结构，按需重建而不写入 `.tdproj` 文件。
  - **信号场/列车所行与不完全车次轴外起终点标注（已实现）**：`DiagramRenderOptions::showSignalBoxes` 与 `showDepots` 分别独立控制运行图与左侧紧凑线路表中的信号场 `[信]` 行与列车所 `[库]` 行显隐（隐藏不改变物理 `occurrences` 索引）；当车次仅部分区间落在当前纵轴上时，`AxisTimetableSpan` 自动派生首末外线驶入/驶离标记，供 `SchedulingWorkbench` 外延行/邻格徽标与 `DiagramCanvasWidget` 斜标绘制。
  - **多复复线平行线网对称展示与交互切换（已实现）**：`populateAxisMetadata` 仅将同 `SectionNet` 的对向区间写入 `axis.oppositeSectionIds`（同时保留逻辑线路显式 `reverseSectionIds` 绑定），同走廊其余平行 `SectionNet` 区间由 `DiagramRenderOptions::includeOtherParallelNets` 正反对称控制（倒置纵轴后仍严格对称），并由运行图工作台「显示」菜单中的「含平行线网」选项驱动；`DiagramStationRow` 携带每跳 `nextHopSectionId`/`nextHopSectionNetId`/`nextHopSectionNetName`/`nextHopHasParallelNets` 供 `DiagramCanvasWidget` 绘制可点击线网徽标，并支持经由 `DiagramService::switchAxisHopSectionNet`/`switchAxisAllParallelHopsToNet` 逐段或整轴切换线网，左侧排图停站表同步提供所属线网列与逐段可撤销切轨下拉。

#### 排图工作台的视图与编辑状态

- 主窗口切换工作区时通过 `setWorkspaceActive` 通知排图工作台。工作台隐藏期间合并待更新的轴、车次、时刻和画布标记，激活或主动读取时再更新。工程重置和草稿失效仍即时处理。
- 线网抽屉和排图工作台用 [PanelRefresh.h](../src/gui/PanelRefresh.h) 托管子页。托管页隐藏时记录更新请求，首次显示或主动读取相关数据时刷新。独立控件沿用即时刷新。冲突画布启用时与冲突表同步。车次选择器首次弹出或显式访问树时才填充车次。

- `SchedulingWorkbench` 首次按有效线路建立纵轴。没有有效线路时，优先使用当前有路径的非模板车次，再按车次号寻找可用车次。用户手动选轴或加载已存视图后，普通刷新保留其选择。顶栏主动选车同步编辑对象，程序调用 `selectTrainAxis` 仍可单独设置纵轴。
- 「聚焦车次」按当前列车路径建轴，使用运行图投影的首末时刻并在两端各留至少 10 分钟，按运营日秒数支持跨午夜。画布单击选车时保留侧栏显隐及当前页面，双击打开单车时刻表。侧栏与底栏的显隐、面板宽高和聚焦状态属于窗口临时状态。
- 运行图区、顶部时间轴和站名列的普通滚轮均上下滚动，到达边界时保持原位。Ctrl + 滚轮以指针为中心缩放时间，Alt + 滚轮调整站距，Shift + 滚轮水平移动。底栏高度、纵向滚动范围及冲突模式不改变这些操作。
- 「车次时段」只用于初始定位。首次按车次建轴、主动聚焦和冲突跳转都保留至少全天及本轴跨日列车所需的时间范围，通过水平缩放和滚动定位本车。缩小即可查看前后班次，手动选定「全天」或「运营日」时仍按对应边界显示。
- 主动聚焦时保存进入前的轴、时段、缩放、滚动、筛选及面板布局。聚焦态下顶栏同步显示「仅突出本车 / 同时突出相关车次」两档选择（`focusModeCombo_`）：切到「同时突出相关车次」后，由纯 C++ `DiagramService::analyzeRelatedTrains` 按实际物理区间、车站、方向与时段识别单线正常交会、同向站内待避越行及当前冲突等级下的真实冲突（严格排除不同平行 `SectionNet` 上的纯图形交叉），画布保留本车与关联车次辨识度、降低其余无关车次透明度，并在悬停关联车次时于状态栏提示地点、时刻与原因；切车或点「退出聚焦」/按 Esc 恢复视图时自动清除关联结果，编辑对象和时刻表修改保留。左右工作区中的侧栏与底栏各有独立收起按钮。
- 车次号支持自动、仅选中及悬停、隐藏三种模式。跨线发到文字默认只显示选中和悬停车次。通过站隐藏圆点，停车节点默认仅交互时显示，可切换为仅选中、全部或始终隐藏。常规视图只有主动聚焦时才弱化其他车次。
- 左侧「时刻表」页直接承载基于 `QAbstractTableModel`、`QTableView`、现代扁平自绘表头（`TrainHeaderView` / `StationHeaderView`）与 `QStyledItemDelegate` 的按需取数紧凑线路时刻表（`LineTimetableModel` / `LineTimetableWidget`，无冗余的嵌入式单车/对照子标签栏）：顶部固定粘顶两行车次头（完整车次号 + 种别简称与顶部种别色条），其下为视觉独立的可折叠车次信息区（号段、列车名、始发/终到，并预留 `RollingStock` 车底运用扩展槽，随滚动自然移出）；左侧现代扁平车站表头对多行到发站自动纵向合并站名并仅悬停显示极细展开箭头；站台/股道采用单元格左侧纵向合并竖条（勾选「显示股道/站台」时在运行中格子展开 18–22px 显示纯短编号并跨越到发两行，未运行格子不展开股道栏并居中显示符号，未勾选时收起不占列宽，绝不插平级股道横行；车次列间分隔线加深为 `#94A3B8` 以与格内淡色股道细分线拉开层次）；提供自动选择（支持自定义 0–10 级车站默认规则）/只到/只发/自定义四种全局行显示模式、紧凑（58px 基础宽度，四位时分与右上角小字非零秒数）/标准（74px）/详细（96px）三档密度（普通态与左栏最大化态保持同步）、矢量绘制的细长日式符号（淡灰 `‥` 表示未运行或不适用、仅中间经由他线绕行显示 `||`、`ㇾ` 表示通过、`…` 表示缺时刻、`〇` 表示终着）与文字切换及图例、方向/车种/站点/区段/时段独立筛选与同步运行图、冲突红角标，以及跨筛选/倒置/改点按 `(TrainID, OccurrenceID, FieldType)` 恢复阅读位置；双击左侧站台竖条调用 `TrackPickerDialog`，双击时间区按字段原位编辑（Enter 提交 `ModifyScheduleCommand`，Esc 先取消编辑，`Ctrl+C` 复制原始时刻与停站类型），双击车次表头打开独立时刻表编辑器。随基底同步的派生班次需从基底修改或先解除同步。
- 多车高亮联动采用无子页签的轻量方案：支持运行图 `Ctrl + 单击`（含多候选浮层 Ctrl 模式）、线路表右键「加入/取消图上高亮」及底部 `GlobalConflictPanel`「高亮冲突双方」多入口固定高亮多趟车次，临时浏览其他车次时保留高亮集合，`DiagramCanvasWidget` 同步突出全部高亮车次、弱化其余无关运行线；当存在高亮车次时，左侧线路时刻表工具栏按需露出「仅看高亮 (N)」与「清除高亮」控件（勾选后表格仅展示这几趟高亮车次便于直接对比，无高亮车次时自动隐藏零占地）。
- 打开「全网冲突」后，画布按 `GlobalConflictPanel` 筛选后的 `canvasConflicts()`（不受「只看当前视野」裁剪，避免平移时视野外冲突丢失）绘制，并同步向冲突栏回传 `axisVisibleConflictKeys()` 与 `viewportVisibleConflictKeys()` 驱动**全网活跃 / 筛选后 / 当前轴可见 / 当前视野**计数、「只看当前视野」过滤与三种清晰空状态（无冲突 / 被筛选隐藏 / 位于其他线路或视野外）。冲突分析提供 `ConflictAnalysisLevel` 三档（`Light` 仅单线相撞/区间越行，`Medium` 叠加可配置安全追踪间隔与区间 `minHeadway` 取较大值，`Heavy` 叠加独立股道/站台重叠），其中 Free 版界面锁定轻度、Support 版开放全三档及安全追踪间隔微调，且底部冲突表、运行图分类型冲突图形与左侧线路表红角标三处严格统一口径；冲突栏提供「上一条 / 下一条」连续浏览与改点刷新后按 `conflictKey` 保选，详情区按 `GlobalConflict` 结构化明细并列显示实际/要求/缺少间隔秒数或双方占用起止与重叠秒数，并提供「调整车次 A」「调整车次 B」（在轴直达左表经停格、跨轴直开单车编辑器）、「定位到冲突」（跨轴前提示目标线路，切轴后露出「返回原视图」一键还原 `ConflictOriginSnapshot`，且保持全天时间边界可随时缩回）与「高亮冲突双方 / 退出对比」（复用阶段 4 多车固定高亮与左表「仅看高亮」，退出一键还原 `ConflictCompareSnapshot`）。左侧线路表另提供可关闭的「与运行图同步」开关：开启时，点击右侧运行图运行线、停站线或车次号标签按点击位置精确跳转至左表对应车次、经停站与到/发格，在左表选格时也在运行图上醒目标出对应时刻节点与停站线（绝不抢镜头平移/缩放）；拖动运行图节点调时期间左表实时以浅蓝高亮预览受影响单元格时刻，支持 Esc/右键取消拖动不写入、松手单步提交；运行图左轴站名栏按本轴站名宽度动态收紧，且支持从左轴右键菜单或左侧「单站」页进入单站时刻表独立全屏查看（含方向/种别/时段切换），按 Esc 或点退出全屏精确还原进入前的工作台尺寸、页签、筛选与滚动位置。普通视图「显示冲突」与全网冲突视图统一采用四类分型图形绘制（冲突车次保留原生运行线颜色：追踪间隔不足绘为原生运行线 + 上下橙色虚线封口 + 半透明橙黄不规则带；单线对向相撞绘为猩红光晕 + 浅玫瑰红底 + 交点白边猩红圆形「×」徽标；区间非法越行绘为洋红光晕 + 剪刀形双三角 + 交叉点白边洋红菱形越行标；同股道/站台重叠绘为紧贴车站水平线的紫色圆角胶囊条与两端起止刻度）。单击冲突区域/徽标时，单命中直接通过 `conflictKey` 双向选中高亮，多条重叠命中弹出紧凑拆解浮层（支持悬停预览、Enter 确认与 Esc 取消），空白处支持拖拽平移；切页或收起时恢复正常绘制和拖动。
- 独立单车时刻表编辑器（`TimetableEditorDialog`）采用 `TimetableService::validateTrainTimetable` 校验引擎与 `TimetableIssues.h` 分组问题导航：顶部仅保留车次摘要、派生车次「查看基底」入口及高频选项（仅看停车站、联动后续、显示秒、跨日风格），把平移/统一停站/插值收拢到「批量调整」菜单、复制/粘贴 TSV/导出 CSV 收拢到「数据交换」菜单、危险初始化收拢至独立入口并在覆写前列出受影响站次清单；底部提供按「错误」「警告」分组的可点击问题树，点击按 `occurrenceId` 与目标字段精准定位，若目标行正被「仅看停车站」隐藏则临时露出该行（不取消筛选勾选），待问题修正或点击「恢复筛选」后自动恢复隐藏；批量调整与顺延前实时展示受影响站数、首末变更站与终到变化，基底车次保存前展示受影响同步派生班次数；`MainWindow::openTimetableEditorForTrain` 以独立非模态 `Qt::Window` 级联打开支持多窗口并排对照，当存在未提交草稿且其他窗口修改了同一车次时，内联弹出差异冲突条允许选择「保留当前草稿」或「放弃草稿并加载最新」，绝不静默覆盖草稿。中间通过站允许留空，由运行图按前后时刻插值，时刻表完整度与校验遵守同一规则。
- 底部「排图推算」页采用宽屏横向结构（左列目标列车与常驻推算基准/默认停站、中列停站规则主表、右列默认折叠的高级运行参数 `paramContentWidget_` 及底部固定摘要操作栏 `planFooterBar`），支持纯只读「预览推算」（不修改工程或撤销栈，实时在表中高亮展示试算到发时刻与历时/停站/影响范围摘要）与「取消修改」无损丢弃草稿；底部「批量排图」页直接内嵌共用组件 `BatchGeneratePanel`（`BatchGenerateTrainsDialog` 作为薄弹窗外壳复用同一逻辑），采用左配置 + 右结构化预览清单布局，支持「按结束时刻 / 按生成数量」双模式、对向回程与号段容量/跳号/重号冲突/受影响派生清单预览，并在 Free 版严格隐藏模板选项、无冲突推荐时段与批量改号入口。
- 路线外驶入/驶出端帽（`DiagramTrainSegment::startsOutsideAxis` / `endsOutsideAxis`）：运行图在所有线外驶入首个在轴时刻点绘制以该点为严格中点的居中实线横帽（总宽 18px），在所有线外驶出最后在轴时刻点绘制三段对称短虚线横帽，覆盖常规视图、密集缓存层、全网冲突视图与 PNG 导出。

#### 运行线、车号与命中检测

1. `DiagramCanvasWidget::State::paintTo` 按当前时间窗、站序、缩放与平移投影运行线。常规视图依次处理普通、悬停、选中车次，并在开启「显示冲突」时复用分类型冲突绘制器 `drawConflicts`；全网冲突视图下无关车次浅灰退后、涉事车次保留原生色并按筛选结果叠画四类冲突图形、选中强调（非选中淡化）与多冲突重叠命中拆解。
2. `planNumberFans` 根据实际标注端点排序。同侧、同纵坐标且横向跨度在 18 个逻辑像素内的一组端点优先向左右分层展开。可达上下沿的车次放入标注带，每侧默认两行、可设一至四行，短视口自动减行。两端都在图内的车次可就近标注。
3. `LabelObstacleIndex` 同时记录文字框和引线。候选位置须避开已占用区域，按引线长度、折点、交叉和重叠成本比较，提前跳过不可能更优的候选。选中和悬停车次优先。极密区域仍可能因空间不足省略部分车号。
4. 屏幕绘制时重建运行线、车号和冲突的命中数据。运行线先按扩展后的线段包围盒排除无关区域，再计算指针到线段的距离，默认容差为 7 个逻辑像素。线段两端都在屏幕外时，仍需保留穿过视口的部分。导出 PNG 不改写屏幕命中数据。`DiagramCanvasWidget::hitTestTrainCandidates` 返回按距离排序的多候选列表（合并同车次同次经过的相邻线段、保留折返/重复经停的各自 `occurrenceId` 与经过时刻）：单候选沿用直接选车；多候选在松手后贴近指针展开紧凑浮层（`trainCandidatePopup`），展示种别色块、车次号、方向、当前区间/停站与经过时刻，支持悬停与上下键实时驱动独立预览高亮（`previewTrainId`，顶层叠画不破坏普通线缓存，且预览与 Esc 取消绝不切走原选中车、左侧页面或触发排图草稿弹窗），单击或 Enter 确认后再走正常的切车草稿保护与右→左精准定位。

#### 密集运行图的普通线缓存

- **适用范围**　当 `data.trainRuns` 至少有 32 项、车次颜色均不透明且未开启聚焦、全网冲突或全部停车节点时，屏幕绘制可复用 `LineLayer`。导出和不满足条件的视图直接绘制。缓存不含选中车次，悬停与选中高亮重新叠画。车次号、分钟标注和调时预览按当前帧处理。
- **失效条件**　更换显示数据或调用 `setTimeRange` 时清空缓存。复用前核对绘图区、时间起止、选中车次、横纵缩放和设备像素比。图层四周预留 104 个逻辑像素，单轴偏移不超过 100 且映射为整数物理像素时可平移复用。超过 16 × 1024 × 1024 个物理像素或图像分配失败时直接绘制。
- **线程边界**　界面线程先投影并剔除视口及预留区外的线段，再用 Qt 线程池分担最多 8 个互不重叠的水平像素带。各任务只读投影结果并写入自己的像素行，不操作控件。线程池忙时由当前线程绘制，合成前等待全部任务完成。
- **回归检查**　`Phase5WorkbenchSmokeTest` 覆盖密集引线、平移复用、切换时域、替换车次数据、跨屏长线与导出隔离。图层、标注排布和命中数据均不写入 `.tdproj`，也不参与撤销栈。

### 4. `ProjectDocument`（工程文件顶层结构）
```text
ProjectDocument (src/core/Data.h)
├── schemaVersion        (文件格式版本号，当前为 1)
├── railwayNetwork       (唯一权威拓扑：Station / Section / SectionNet / Line / StationLevelConfig)
├── trainTypes           (列车种别集合)
├── trains               (列车及时刻表集合)
├── networkLayouts       (多套独立线路图布局：layout_default, ...)
├── diagramConfigs       (多套独立运行图配置)
├── trainNumberRanges    (自定义列车车次号段集合：unordered_map<NumberRangeID, TrainNumberRange>)
├── editorDefaults       (工程默认编辑配置：ProjectEditorDefaults，含默认引出区间类型、新建车站默认等级与独立信号场折返开关 allowSignalBoxTurnback)
└── nimbySyncBinding     (工程级 NIMBY 存档绑定与增量同步状态：NimbySyncBinding，含 boundSavePath / autoWatchSave / lastSaveRelease / lastSyncFingerprint / ignoredNimbyScheduleIds)
```

---

## 六、Application Layer：命令系统与变更通知

### 1. 纯 C++17 会话管理与统一命令系统（`ProjectSession` + `EditorCommand`）
所有对核心数据或布局数据的修改统一封装为纯 C++17 命令对象 `EditorCommand`（定义于 [Commands.h](../src/app/Commands.h) 与 [TrainCommands.h](../src/app/TrainCommands.h)），由纯 C++ 会话容器 **`app::ProjectSession`**（[ProjectSession.h](../src/app/ProjectSession.h)，**不使用 `QUndoStack`**）直接管理撤销/重做栈（`stack_` 与 `cursor_`）、保存点游标（`savedCursor_` 与 `isDirty()`）、稳定 ID 生成器（`generateId`）、命令合并与批量更新守卫：

- **代表性命令与复合命令构造器（均已实现）**：
  - 车站与布局：`CreateStationCommand`、`ModifyStationCommand`、`MoveStationCommand`、`MoveStationLabelCommand`、`BatchMoveStationLabelsCommand`、`AutoLayoutStationLabelsCommand`、`SetStationVisibleCommand`、`ModifyStationLevelConfigCommand`、`ModifyProjectEditorDefaultsCommand`、`ModifyNimbySyncBindingCommand`、`CreateLayoutCommand`、`ModifyLayoutCommand`、`DeleteLayoutCommand`、`AddStationToLayoutCommand`、`RemoveStationFromLayoutCommand`、`AddSectionToLayoutCommand`、`RemoveSectionFromLayoutCommand`
  - 区间与逻辑线：`CreateSectionCommand`、`RebalanceParallelSectionsCommand`、`DeleteSectionRawCommand`、`ModifySectionCommand`、`ChangeSectionNetCommand`、`FlipSectionDirectionCommand`、`ModifySectionLayoutCommand`、`CreateSectionNetCommand`、`ModifySectionNetCommand`、`DeleteSectionNetCommand`、`CreateLineCommand`、`EditLineCommand`、`DeleteLineCommand`、`ModifyLineLayoutCommand`
  - 级联与拓扑宏命令构造器：`buildCascadeDeleteStationCommand`、`buildCascadeDeleteSectionCommand`、`buildCreateDoubleTrackCommand`、`buildSplitSectionWithStationCommand`、`buildSplitSectionsWithSignalBoxCommand`（支持勾选部分或全部平行区间插入信号场及无损迁移路径/时刻）、`buildPasteSelectionCommand`；上述删改区间命令与 `FlipSectionDirectionCommand` 同步自动清理/重映射节点 `forbiddenTransitions`。
  - 运行图配置与车次/种别/号段：`CreateDiagramConfigCommand`、`ModifyDiagramConfigCommand`、`DeleteDiagramConfigCommand`、`CreateTrainTypeCommand`、`ModifyTrainTypeCommand`、`DeleteTrainTypeCommand`、`ResetDefaultTrainTypesCommand`、`CreateTrainCommand`、`ModifyTrainCommand`、`ReplaceTrainCommand`、`DeleteTrainCommand`、`SetTrainTemplateOptionsCommand`、`SetTrainRouteCommand`、`ClearTrainRouteCommand`、`CreateTrainNumberRangeCommand`、`ModifyTrainNumberRangeCommand`、`DeleteTrainNumberRangeCommand`
  - 时刻表与批量派生：`ModifyScheduleCommand`、`InitializeScheduleCommand`、`ShiftScheduleCommand`、`FillInterpolationCommand`、`buildBatchGenerateByTimeRangeCommand`、`buildBatchDuplicateTrainsCommand`、`buildReverseDuplicateTrainCommand`（其中修改基底列车时刻/停站时，上述时刻命令会按 `baseTimeOffsetSeconds` 自动级联同步所有 `syncWithBase == true` 的子车次，并在单步 `Undo` 中还原）
- **命令合并（`mergeWith`）**：`ProjectSession::execute(cmd, allowMerge)` 在栈顶同 `commandId()` 命令兼容时调用 `EditorCommand::mergeWith()`（如 `MoveStationCommand`、`ModifySectionLayoutCommand`、`ModifyStationCommand`、`ModifySectionCommand`、`ModifyScheduleCommand` 等），将连续拖拽或属性微调合并为单步撤销。
  - **S1 保存点风险**　[ProjectSession.cpp](../src/app/ProjectSession.cpp) 保存成功后记录 `savedCursor_ = cursor_` 并清除强制脏标记。若下一次操作合并到栈顶，游标不前进，`isDirty()` 可能仍为假。关闭提示和自动恢复都依赖这一判断。计划禁止跨保存点合并，保留同侧微调合并。
- **复合命令与失败路径**　[MacroCommand](../src/app/Commands.cpp) 将级联删除、拆站、批量编辑、导入和 AI 合并等操作按单条历史记录管理。执行失败时会尝试逆序撤销已执行的子命令，但未检查补偿结果。逆序撤销中途失败会直接返回，已撤销部分没有恢复，会话游标也未移动。S1 需覆盖执行、撤销、重做及补偿失败。
- **`BatchUpdateGuard`（RAII 嵌套批量更新守卫）**：在作用域内通过 `beginBatchUpdate()` / `endBatchUpdate()` 暂存所有 `DataChangedEvent`，最外层守卫析构时去重合并为单次批量通知，避免多步命令引发视图反复重绘。

### 2. 数据变更通知机制（`DataChangedEvent`）与 `QtSessionBridge`
命令执行或撤销后，由 `ProjectSession` 触发结构化的变更事件回调（核心层不依赖 Qt 信号槽），再由 GUI 层的 **`QtSessionBridge`**（[QtSessionBridge.h](../src/gui/QtSessionBridge.h)）桥接为 Qt Signal（`dataChanged`、`documentReset`、`activeLayoutChanged`、`sessionStateChanged`、`statusMessage`），驱动各独立视图按需局部刷新：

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
        TrainNumberRange,
        ProjectDefaults,
        NimbySyncBinding
    };
    enum class ChangeType { Created, Modified, Deleted };
    EntityType entity;
    ChangeType change;
    std::string entityId;  // 受影响实体的 ID
};
```

### 3. 绘图数据准备与业务分析服务（`topodia_logic`）
在 `Logic` 与 `GUI` 之间，画布与表格不直接拼接 `Train`、`TrainRoute`、`Schedule` 原始数据，而是由纯 C++17 服务预先整理派生投影后交由 Qt 视图渲染：
- **`DiagramService` & `DiagramDisplayData`**：构建 `DiagramAxis`、运行线分段（自动完成未填时刻 `Pass` 站线性插值）、纵轴对齐时刻矩阵 `AxisTimetableColumn` 与区间冲突高亮，并自动过滤 `Train::isTemplateOnly == true` 的基底模板车次；提供 `buildPreviewTrainRuns` 与 `expandPreviewWithSyncedChildren` 免深拷贝全工程直接投影单车/多车（含模板同步派生班次）候选虚线运行线；配合 `TrainSchedulePlan` 与 `StationStopRule` 支持单站定制排图推算。视图层 `DiagramCanvasWidget` 支持在普通与冲突分析视图下叠加多车虚线预览（不写入 PNG 导出、不干扰真实线命中与拖拽）、可选「站序对齐」纵坐标投影（直接映射 `LineTimetableWidget` 各站实际行中心 Y 并对隐藏站插值，不篡改原始 `yNormalized` 或区间运行时分；导出图像始终保持完整比例纵轴与完整站名栏）、路线外驶入（实线横）/驶出（虚线横）T 型端帽，并通过运行线时间/站序包围盒裁剪、同视口几何命中复用、小幅平移标签槽位复用及被避让车次顶层临时悬停标牌（零干扰正在编辑的车次）保证密集运行图交互流畅稳定。
- **`StationTimetableService`**：按车站查询停靠/通过列车列表，自动过滤 `isTemplateOnly` 车次，并沿列车径路解析各次经停的入站/出站相邻站（`prevStationId`/`nextStationId`，自动跳过中间独立信号场），支撑单站时刻表按实际相邻进路多选筛选与「不显示终着」过滤。
- **`StationTrackQuery` & 独立股道 `ConflictChecker`**：`StationTrackQuery`（纯 C++17，零 Qt）基于列车进出站区间求可达股道交集，返回方向限制、能力兼容状态及同时段占用车次与释放时刻，供独立时刻表、底部排图推算表与左侧线路时刻表共用；`ConflictChecker` 按独立股道 ID 判定占用重叠（忽略 `platformAppearances` 站台分组以避免岛式站台误报），无 `trackId` 时对旧文本 `platform` 走兼容分支并标明依据；`TimetableService::validateTrainTimetable` 校验股道办客/正线能力与进出站可达性。
- **`ConflictChecker` / `MeetingAnalyzer` / `AssistScheduler` / `RunTimeCalibrator`**：提供全网/增量冲突扫描（`SingleTrackHeadOn`、`HeadwayViolation`、`IllegalOvertake`、`PlatformOverlap`）及 `compareSchedulePreview` 局部增量前后对比（输出 `ScheduleConflictDiff` 的 `resolved` / `introduced` / `persisting`，免修改原 `ProjectDocument`）、单线会车与避让站推荐、**零拷贝增量冲突智能消解**（`AssistScheduler::generateConflictFixes` 彻底移除候选循环内的全工程拷贝与 `checkAll`，改用 `compareSchedulePreview` 配合 `AssistFixBudgetOptions` 的回溯停站数/候选数/耗时三道预算护栏，支持「NIMBY 写回兼容模式」按基底模板联动停站、按 `OperatingEntry` 分组联动平移并自动过滤不可写回的新增停站策略；`findConflictFreeSlots` 采用单次预索引目标路径区间穿越与股道/站台占用 + `prefixMaxLeave` 二分窗口剪枝，毫秒级返回与 `ConflictChecker::checkAll` 严格等价的候选槽位）及区间基准运行时间标定。
- **按需/局部刷新**：`NetworkScene`、`SchedulingWorkbench`、`MainWindow` 监听 `QtSessionBridge::dataChanged` 与 `documentReset`，按事件类型与 `entityId` 局部更新图元或按需重建运行图投影，避免无关重算。

### 4. 统一错误传播机制（`OperationResult`）
各层可失败操作统一返回纯 C++ 模板 `OperationResult<T>`（含 `OperationResult<void>` 特化），而非依赖异常或静默失败：

```cpp
template <typename T>
struct OperationResult {
    bool success = false;
    T value{};
    std::string errorCode;
    std::string errorMessage;
};
```

- `PathFinder::findRoutes` 找不到路径 → 返回 `OperationResult` 附带结构化错误码与 `ReachabilityInfo` 诊断原因，而非抛异常。
- `CreateSectionCommand` 违反 `isDoubleLine` 约束 → 命令拒绝执行并返回 `errorMessage`，由 `QtSessionBridge` 转为 `statusMessage` 错误提示或弹窗展示。
- `ProjectParser` 加载到格式或版本错误 → 返回失败码（如 `JSON_PARSE_ERROR`、`UNSUPPORTED_FUTURE_SCHEMA`）或加载结果与 `validationIssues` 列表。

---

## 七、Validation：分级校验与结果结构

校验模块（[Validation.cpp](../src/core/Validation.cpp)）返回结构化的 **`ValidationResult`**（包含 `severity`、`errorCode`、`message` 与 `relatedEntityIds`），以便 GUI 直接定位高亮出错对象。`ProjectValidator` 将校验分为四个级别：

| 校验级别 | 触发时机 | 已实现典型校验规则与错误码 |
| :--- | :--- | :--- |
| **基础校验 (`Basic`)** | 每次字段/命令修改 | `schemaVersion > 0`（`INVALID_SCHEMA_VERSION`）；实体 ID 非空且与容器键一致（`INVALID_*_ID`）；车站/集合/线路/种别名称非空与车次号非空；`Station.level` 在 `0–10`；`Duration` 与 `ServiceTime` 非负（`NEGATIVE_DURATION` / `NEGATIVE_SERVICE_TIME`）；`TrainType` `runTimeFactor > 0` 且两层继承无环（`SELF_PARENT_TRAIN_TYPE` / `MISSING_PARENT_TRAIN_TYPE` / `TRAIN_TYPE_DEPTH_EXCEEDED`）；`DiagramConfig` 时段合法；`TrainNumberRange` 纯 ASCII 字母前缀、起止步长边界（`INVALID_NUMBER_RANGE_PREFIX` / `INVALID_NUMBER_RANGE_BOUNDS`）及多层级父子号段约束（`SELF_PARENT_NUMBER_RANGE` / `MISSING_PARENT_NUMBER_RANGE` / `NUMBER_RANGE_CYCLE` / `NUMBER_RANGE_PARENT_PREFIX_MISMATCH` / `NUMBER_RANGE_OUTSIDE_PARENT_BOUNDS`）；`Train::nimbySource` 非空时 `scheduleId` 非空与索引/时长基线合法（`EMPTY_NIMBY_SOURCE_SCHEDULE_ID` / `INVALID_NIMBY_LEG_INDEX` / `INVALID_NIMBY_ENTRY_INDEX` / `NEGATIVE_NIMBY_ORDER_ID` / `INVALID_NIMBY_DISPATCH_INDEX` / `NEGATIVE_NIMBY_DURATION` / `INVALID_NIMBY_STOP_INDEX`）。 |
| **结构校验 (`Structural`)** | 实体增删或拓扑修改后 | `Section` 端点存在且非自环（`MISSING_SECTION_ENDPOINT` / `SELF_LOOP_SECTION`），并满足所属 `SectionNet` 的 `isDoubleLine` 单/复线物理方向合法组合；`Line` 站点/区间连续性、遍历方向匹配与支线 `parentLineId` 无环；`Train` 关联种别存在；`TrainRoute` `occurrenceId` 非空不重复、区间端点/方向匹配、独立信号场禁止作首末站（`SIGNAL_BOX_ENDPOINT_FORBIDDEN`）及进路不违反 `forbiddenTransitions` 或信号场同轨折返限制（`NODE_TRANSITION_FORBIDDEN`）；`ScheduleRecord` 与 `TrainRoute` 一致、独立信号场禁止停车（`SIGNAL_BOX_STOP_FORBIDDEN`）且符合 `StopType` 语义（`STOP_TYPE_NONE_HAS_TIME`、`PASS_HAS_ARRIVAL_TIME`、`ARRIVAL_AFTER_DEPARTURE`）。 |
| **全局校验 (`Global`)** | 保存、导入、手动全局检查 | 是否包含默认 `SectionNet`（`MISSING_DEFAULT_NET`）；检测无连接区间的孤立车站（`ISOLATED_STATION`——`ProjectValidator::hasBlockingErrors` 明确将其作为非阻断提醒）；`NetworkLayout` 与 `DiagramConfig` 中悬空实体引用（`LAYOUT_DANGLING_*` / `DIAGRAM_DANGLING_*`）；以及节点 `forbiddenTransitions` 悬空区间引用（`NODE_STALE_TRANSITION`）。 |
| **业务警告 (`BusinessWarning`)** | 用户主动检查或排图分析 | 单站不完整路径（`INCOMPLETE_ROUTE`）；跨站时刻倒流（`SCHEDULE_TIME_INVERSION`）；同区间时空重叠（`SECTION_TIME_CONFLICT`）；同向追踪间隔不足 `minHeadway`（`HEADWAY_VIOLATION`）；重复车次号（`DUPLICATE_TRAIN_NUMBER`）；同级兄弟车次号段区间重叠（`NUMBER_RANGE_SIBLING_OVERLAP`）。标记 `Train::isTemplateOnly == true` 的模板基底车次自动排除在重复车次号与区间占用冲突告警之外。 |

---

## 八、Data Persistence：文件读写与事务规范

当前持久化实现位于 [Persistence.cpp](../src/core/Persistence.cpp)：

1. **纯 C++17 JSON 序列化与规范**：使用基于自研 `topodia::json::JsonValue` 的 `ProjectParser` 与 `ProjectWriter` 处理 `ProjectDocument`（统一 `.tdproj` / `.json` 格式），包含 `schemaVersion` 字段（当前 `kCurrentSchemaVersion = 1`）与版本护栏 `ProjectParser::migrateJsonIfNeeded`。针对可选扩展字段（如 `Station.{kind, forbiddenTransitions}`、`StationLayout.locked`、`SectionLayout.waypoints`、`LineLayout.useParentColor`、`TrainRoute.anchorOccurrenceIds`、`Train.{isTemplateOnly, baseTrainId, syncWithBase, baseTimeOffsetSeconds, nimbySource}`、`trainNumberRanges`、`editorDefaults` 及 `nimbySyncBinding`）在全空/`nullopt` 时省略写出，缺省读取安全回退默认值。
2. **Windows UTF-8 路径支持**：`ProjectParser` 与 `ProjectWriter` 统一使用 `std::filesystem::u8path`（`pathFromUtf8`）构造文件系统路径（`loadFromFile` 在打开失败时保留 `fs::path` 回退），原生兼容 Windows 中文及多语种目录与文件名。
3. **临时文件与备份**　`writeAtomicFile` 先写 `<目标>.tmp` 并检查流状态。启用备份且目标存在时，`copyFileOverwrite` 删除旧 `.bak` 后再写备份。首次 `fs::rename` 失败时可能删除旧目标后重试。备份和工程各有失败窗口，恢复快照也使用同一写入函数。S1 将分别验证占用、中断、写入及替换失败时的可恢复性。
4. **加载时平行区间重叠兼容修复**：`ProjectParser::parseFromString` 反序列化完成后自动调用 `rebalanceOverlappingParallelSectionsOnLoad`，对各 `NetworkLayout` 中可见平行区间的 `parallelOffset` 做重叠检测并自动均匀重排，防止历史工程打开后多线视觉重合。
5. **NIMBY 存档的单步 `MacroCommand` 导入**
   - NIMBY Rails 存档全量导入（`NimbySaveStationImporter::buildImportCommand` 在 `splitMultiTrackCorridors` 默认开启下，通过走廊级 2-Port 顶点不相交最大流、信号场成对平行长渡线首汇入道岔补收与场内越界末点裁剪、统一屏幕坐标系 `(sx = mercatorX, sy = -mercatorY)` 与画布法向 `(-ty, tx)` 对齐的横截面分束排序 `orderByCrossSection`、规范几何朝向居中对称排布、跨站物理连通束对齐与紧密四线共享中心折线，生成车站、信号场、可复用平行 `SectionNet` 如 `nimby_net_2`、复线区间/路径点、按束分网的独立信号场及多向分岔普通车站（`≥3` 邻接方向）物理 `forbiddenTransitions` 进路约束及记录平行线网提示的 `NimbyTrackCorridorIndex`；`NimbySaveTimetableImporter::appendImportCommands` 与 `NimbySaveSyncDiff` 结合物理轨道追踪逐跳提示与 `0x6` 主站台/显式途经 `TrackID` 执行精准走廊线网重映射与增量同步线网/人工进路保留，Support 模式按模板+派生同步链导入，Free 模式由 `createTemplateTrains = false` 直接生成独立完整车次）先在只读预览与重映射阶段生成候选数据，经用户确认后再打包为单个 **`app::MacroCommand`** 一次性事务写入 `ProjectDocument`，严禁解析过程中途篡改现有工程，并确保单步 `Undo/Redo` 完整回退。
   - **NIMBY `0x8` 轨道信号解析与真实单向/信号场联锁推导**：`NimbySaveRawParser` 从解压字节流直接解码 41 字节 `0x8` 轨道信号记录（`NimbyRawTrackSignal`，含 `BlockSignal=0` 单向闭塞信号、`PathSignal=6` 进路信号机、`BlockBalise=8` 闭塞应答器），方向字节直接相对轨道节点 `connA -> connB`（与轨道节点头 `tdir` 无关）；经九州与 JR 四国双真档实证核验，仅 `BlockSignal (kind=0)` 强制禁止逆向，`PathSignal (kind=6)` 与 `BlockBalise (kind=8)` 允许背面通行。`NimbyTrackVoronoiBuilder` 据此沿单线干线及末端“单线入口侧唯一连通”道岔主干段推导单线区间真实 `inferredDirection`（免疫车站会让线信号，并在首次导入与 Support 增量同步中生效），同时对独立信号场执行信号感知 2-Port 进路推导（过滤已单向禁入/禁出腿的冗余禁行）、对站内无站台物理通过线叠加正向信号判向，而普通客运站站场咽喉与站内进路保持纯物理道岔连通以保障同侧折返与全股道调度。
   - **6.7-P1a 轨道记录和区间方向**　读取非零速度字段和带名站台时额外检查连接互指。导入临时结构 `NimbyRawTrackNode::branchT` 保留道岔在父轨上的接入位置，未知值为负。对普通车站间推断为单向的单跨界区间，在正向可达的前提下，分别核对同一跨界边与连续平行主链的反向路径。按入口、出口之间实际经过的闭塞信号判向，禁止借其他车站支路绕行。工程格式不变。
   - **当前方向阻断**　全日本気仙沼線 BRT 小金沢至本吉仍有一处方向规则待核实。工程导入成功不代表通过 AI 合并校验。默认预览与手动全选的导入范围不同，错误数应分开核对。
   - **S2 输入边界**　[NimbyZstdCodec.cpp](../src/import/NimbyZstdCodec.cpp) 的未知长度流可能在输入耗尽但帧未完成时返回成功。是否会被后续解析拦下需分层测试。[NimbySaveRawParser.cpp](../src/import/NimbySaveRawParser.cpp) 在槽位确认前按候选数量预分配容器，异常输入的实际成本待测。
   - **相邻停站间的路径还原**。导入时，`NimbyTrackCorridorIndex` 按有序站对、两端站台轨道 ID 和有序路径点建立临时索引。`segmentCorridorNets` 保存逐区间的平行线网提示，`segmentStationPaths` 保存物理轨道经过的车站、信号场序列（含两端）。仅采纳端点吻合、归属完整且合并连续重复后没有回环的多区间序列。两个索引均不写入工程文件。
   - `NimbyRouteRemapper` 优先沿该站序逐段检查区间方向、进站区间与站内进路，以上一段实际到达的区间约束下一段出站。没有可靠站序或无法合法通行时，沿用原有直连、搜索及可选方向回退规则。路径缓存区分站台和路径点顺序，避免相同站对的不同经由相互覆盖。
6. **自动恢复（Auto-Recovery）**：`QtSessionBridge` 启动 3 分钟周期定时器，在工程已绑定文件路径且 `isDirty()` 时调用 `ProjectWriter::saveRecoverySnapshot` 写出 `<项目名>.tdrecovery`（底层同样走 `writeAtomicFile`）；正常退出或手动保存后由 `removeRecoverySnapshot` 清理；启动打开文件发现残留恢复文件时提示用户恢复或丢弃。
7. **存档同步与扩展边界**
   - **普通导入的车次所有权**　`NimbySaveTimetableImporter::appendImportCommands` 按原先的运行线、模板和班次顺序准备一条 [ImportTrainsCommand](../src/app/TrainCommands.h)。写入前逐项校验，空车次表与命令交换容器，非空表仅转移本批节点。撤销先检查本批全部 ID，再把车次交回命令，重做再次校验。命令和工程只保留一份完整车次，创建通知按原序，删除通知按逆序。上层沿用 `MacroCommand` 的失败回滚与单步撤销。手动创建及 Support 增量同步仍按原路径处理。
   - **有效路网预演**　`buildEffectiveNetworkPreview` 从输入工程读取当前布局中的站点坐标并构造命令。临时工程只复制路网，不复制车次、时刻表及各布局。真实提交仍按原规则布置标签与平行区间。
   - **后台导入与同步**　[任务运行器](../src/gui/NimbyImportTask.h) 让工作线程持有独立的输入、进度状态和结果。普通导入复制当前布局、路网、种别、号段、车次标识及占号信息。增量同步还保留车次来源、路径、编组、方向和模板派生匹配信息。工作线程不读取活动工程或控件，阶段与数量由主线程定时获取。原有同步编程接口保留。
   - [导入向导](../src/gui/NimbySaveImportDialogTasks.cpp) 在主线程分批填表，任务完成前禁用冲突操作。关闭、取消、变更工程或布局使旧任务失效，按任务代次丢弃旧结果。后台准备命令后，主线程按原规则校验并执行一个可撤销操作。取消不会提交部分变更，单次解压及最终提交无法中断。
   - **全选与重算**　同一选择不重复预演。普通导入仅改变运行线时复用既有路径与班次，重新统计和分号。车站集合变化则重建路网及下游预览。隐藏行和手动选择须按可见范围验证，Support 差异同步仍走自身匹配与保号逻辑。
   - Support 监听器在后台核对文件指纹并预解析。计算前后指纹不同会丢弃过期结果，监听器重新检查，导入向导提示重新读取。差异横幅与同步向导都在后台计算差异。
   - **Free / Support 扩展挂钩与无损互通**：`SupportExtension`（`src/gui/SupportExtension.h`）统一承载 Support GUI 扩展入口（含单线交会避让站详情摘要 `summarizeConflictMeetingHint` 与兼容交会分析入口、冲突智能消解模态入口与非模态虚线预览入口 `openNonModalConflictAssistFix` / `SupportAssistFixHost`、无冲突时间窗搜索、批量改号、NIMBY 同步/写回、自定义 NIMBY 标签映射评估器与设置页/导入向导管理入口 `createCustomStationTagEvaluator` / `createCustomTagRulesSettingsSection` / `openCustomTagMappingDialog`、Support 进阶/自定义站场模板扩展入口 `extraStationYardTemplates` / `openSaveCustomYardTemplateDialog` / `openManageCustomYardTemplatesDialog`、**Support AI 扩展工具提供器 `createAiExternalToolProvider`**，以及普通车站「站台外观设定」`openStationPlatformAppearanceDialog`）；`Station::platformAppearances` 与 `Station::yard`、`Station::depotDataJson`、`ScheduleRecord::trackId` 均在 `src/core/Persistence.cpp` 保持向后兼容与 Free/Support 无损透传；站内股道删除改派通过 `UpdateStationYardCommand`、按等级批量初始化空白站场通过 `buildBatchApplyStationYardTemplatesCommand`、区间拆分/合并迁移通过 `RemapStationSectionRefsCommand` 纳入工程撤销栈。
   - **本地 MCP AI 辅助接口、大档增量性能优化、高危门禁与全局可视化草稿审阅架构**：纯 C++17 零 Qt 协议与提案引擎 `src/app/AiBridgeService.*` 实现 JSON-RPC 2.0 / MCP `2025-03-26` 工具路由（全部工具 schema 自动预留 `timetableId` 槽位以平滑衔接阶段 7 多独立时刻表）、大档分页过滤与顶层站场占用去重、工程健康概览、Token 友好精简上下文导出、**增量冲突对比（`AiBridgeService::compareConflicts`）与基于 `(documentRevision, pendingVersion, layout)` 的 `effectiveDocumentSnapshot` / `revalidateAllProposals` 版本号缓存**、**连续叠加待审草稿沙箱**（`buildEffectiveDocument` 与 `revalidateAllProposals` 使 AI 可连续执行全链条草稿，支持 `includePendingDraft=true` 与 `discard_pending_proposal`）、**提案分类与已读/未读状态机**（`AiProposalCategory`、`AiDraftBadgeSummary`、`resolveProposalJumpTarget`、`buildDraftVisualOverlay` 覆盖站点名称/简称/类型/等级及站场变更）、统一诊断读取工具 `get_diagnostics_and_recent_errors`（聚合按错误码全量计数、近期 GUI 弹窗/命令失败环形记录与阻塞提案合并报错，关闭警告时经 `ProjectValidator::validateAll(..., false)` 短路提速）以及同步子车次防覆盖保护；GUI 层 `src/gui/AiMcpServer.*` 基于 `Qt6::Network` 实现首次默认关闭、开启后自动持久化记忆状态（`ai/enabled` 启动自动恢复，端口冲突非阻塞提示）、严格绑定 `127.0.0.1`、带 `Host`/`Origin` 防重绑定与默认随机 Bearer 令牌的 Streamable HTTP 服务（通知请求返回 `HTTP 202 Accepted` 空包体，暴露 `documentRevision()` 协同缓存），经 `QtSessionBridge::projectReplaced()` 精准区分布局切换与工程替换（切多布局保留待审提案），自动采集全软件 Warning/Critical 弹窗与操作失败记录，提供顶部一级菜单「AI 助手 → 权限设置」子菜单、完全通用的「一键让 AI 自动接入」主入口与手动 JSON/YAML 配置次入口。所有 AI 写入严禁直写实时 `ProjectDocument`，统一汇入高优先级可折叠非模态悬浮 **「AI 草稿审阅卡片（`AiProposalReviewDialog`）」**（层级功能分类树、单车就地微调、快捷定位跳转、高危二次确认、「合并全部」后单步撤销或零污染丢弃），联动全界面入口 **未读红点 → 已读绿点** 提示，并在 **线路图画布（`NetworkScene` 紫罗兰虚线草稿层）** 与 **排图运行图（`DiagramCanvasWidget` 独立 `aiDraftRuns_` 紫罗兰长虚线与待删叠加层）** 提供全局可视化草稿预览（双画布 PNG 导出严格隔离零污染）。Free 版提供 15 项只读、诊断、全局预览与单车次独立排图提案且零暴露任何模板入口；Support 版经 `support/logic/SupportAiTools.*`（零 Qt，采用 O(affected) 64 位 FNV-1a 防覆盖指纹替代全工程大 JSON 序列化，并支持局部 `checkSections` 冲突定位）与 `SupportExtension::createAiExternalToolProvider`（含只读 `decorateTrainJson`）扩展 **19 项工具（6 项高级只读分析 + 13 项详细写入提案，含 `propose_batch_update_stations` 批量改站与 `propose_batch_update_train_types_or_ranges` 批量改种别/号段）**，总计 **34 个 MCP 工具**。
   - **6.7-P2-1 只读 AI 查询**　每个 `AiBridgeService` 最多保留一个当前查询上下文。工程对象、文档修订、布局、草稿版本、是否读取草稿、冲突级别和安全间隔共同决定能否复用。修订为 0 或 `UINT64_MAX` 时只在单次请求内使用。文档变更、待审内容变化或替换扩展会清空旧结果。列表按非模板车次 ID 排序，无筛选时直接读取请求页。
   - **查询范围和内存**　按车站、区间或车次查询时优先复用相同设置的全量结果，否则用 `ConflictChecker::checkSections` 扫描相关区间和股道。按条件再次筛选并保留完整匹配数。局部结果不能当作全量结果。只保留最近一组冲突和一组校验结果，按向量容量与字符串估算的留存预算分别为 1 GiB 和 128 MiB。超预算仍返回完整结果。这两个数不限制计算中的峰值或整个进程。
   - **扩展和诊断**　`AiExternalToolProvider::createReader` 按当前上下文创建 `AiReadTools`。Support 独立维护模板和派生车次 ID 索引，使用请求内的 `AiConflictLookup` 查询高级冲突。`callExtraTool` 继续处理提案。健康概览和单车结构化诊断使用 `ProjectValidator` 的统一阻断分类，单车只检查能在该车次上判定的问题。
   - **6.7-P2-2 草稿复用**　`AiBridgeService` 按工程对象与可信修订缓存不含业务警告的基线校验，保留已验证的队列前缀。独立车次仅变动描述字段以及具体的 `AiCreateTypeBuilder` 命令可在干净基线上复用工程级结果。命令依赖、单车时刻及种别约束照常检查。无可信修订、基线阻断或无法证明等价时执行完整校验。已发布的工程快照不得原地改写。需要扩展草稿时，独占快照可以复用，有外部持有者时先复制。
   - **合并与界面**　批量合并对当前正式工程重新校验并构造独立可撤销命令。经 `AiMcpServer::executeProposalMerge` 执行时正常发送工程事件，成功清理相应草稿后统一发布一次队列变化，失败保留草稿。高危确认后复核工程修订、布局、队列版本及权限和检测设置。普通 Support 提案通过应用层统一预演，批量生成或修改时仍检查必要的中间结果。
   - **P2-3 待实施**　[AiMcpServer.cpp](../src/gui/AiMcpServer.cpp) 在套接字读取回调内同步调用服务。首条基线检查、复杂提案和首次全网查询可能阻塞界面。后台串行执行、过期结果丢弃与审阅输入合并属于后续计划。
   - **NIMBY 真实站内股道导入、`topodia` 内置标签与 Support 自定义标签映射**：`NimbyTrackVoronoiBuilder` 与 `NimbySaveStationImporter` 在单向导入时依据站台高程、连通分量、物理朝向与 2-Port 轨道/道岔图自动构建普通车站与列车所的 `Station::yard`（覆盖 2 邻站多平行复线物理隔离、跨高程层真实站台保留合层、列车所站台轨自动赋予存车+折返能力且仅保留真实物理旁路通过线、复线旁路按 2 条单向通过线还原、单线旁路还原 1 条双向通过线与尽头车挡识别），`NimbyRouteRemapper` 依据停站主站台轨道 ID 自动绑定 `ScheduleRecord::trackId`；`NimbyTopoDiaTagRules` 仅扫描不区分大小写的 `topodia` 根标签子树执行内置固定规则（`station/signalbox`、`station/depot` 正式导入列车所、`station/level/0..10`、`station/ignore`），并在 `SettingsDialog` 的「NIMBY 标签规则」标签页以 3 列可展开树状结构图清晰呈现；**Support 版**通过 `support/import/NimbyCustomTagRules.*`（零 Qt）与 `support/gui/CustomTagMappingDialog.*` 提供不限于 `topodia` 子树的自定义标签映射规则（完整路径/末级标签名匹配、顺序优先且覆盖内置规则、本地持久化与 JSON 导入导出），经 `NimbyStationImportOptions::customStationTagEvaluator` 回调无耦合接入首次导入与 `NimbySaveSyncDiff` 增量差异同步。
   - **NIMBY 同步与受限写回**　`NimbySaveWatcher` 监听存档目录，`NimbySaveSyncDiff` 负责差异预览与同步。写回由 `NimbySaveTimetableWriter` 输出新副本，经 `isVerifiedSupportedSaveHeader` 精确白名单校验限已验证的 **`1.19.10` 与 `1.20.5`** 格式（两版本容器格式均为 `2`，对象与字节 Span 结构实测完全兼容；其余未验证版本仍严格拦截）。停站时长仅支持模板级调整，单趟偏离时提供副线路引导，区间行驶时分由游戏重新计算。自动化测试已覆盖写回和复读，游戏内实机联测仍待确认。
   - **S1 写回边界**　[写回器](../support/import/NimbySaveTimetableWriter.cpp) 保护源档，但覆盖已有目标副本时会先删除目标再将临时文件改名。回读校验无法消除目标替换失败的窗口。单独验证源档哈希、旧副本可读性与新副本完整性。
   - **存储演进**　当前仍使用单一 JSON 工程文件。S2 核对已支持的 Support 字段在 Free 往返后的保留情况。P4-1 先测实际读写峰值与阻塞，阶段 7 再评估通用未知字段结构。若需分片存储，应单独设计迁移与恢复策略。
