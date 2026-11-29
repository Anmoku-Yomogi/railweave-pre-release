# RailWeave (`preRelease-0.1.0`)

RailWeave 是一款基于 **C++17 + Qt6 Widgets** 开发的桌面端铁路网络拓扑规划、列车时刻表编辑与列车运行图（排图）综合编辑器。

> **架构设计文档**：详见 [design/ArchitectureDesign.md](design/ArchitectureDesign.md)

---

## 核心特性

### 1. 线路图工作台（Network Workbench）
- **动态画布与多布局管理**：支持无级缩放（1.5%–800%）、自适应画布活动范围、多套独立 `NetworkLayout` 坐标与显隐视图配置。
- **车站与区间建模**：
  - 支持 `SectionNet`（单线 / 复线规则校验）与逻辑线路 `Line` 管理。
  - 右键车站可按默认连接区间类型以 **固定 45° 步进方向** 引出新车站。
  - 独立「**快速新增 / 修改区间**」工具（默认快捷键 `Q`）：点选起终点站一键创建区间，或框选/点选区间一键批量转换单复线与方向；同时保留传统对话框创建模式。
  - 平行复线与多复线区间自动以紧凑对称间距（`8.0 px` 中心距）防重叠绘制，支持 0/1/2 点贝塞尔曲线控制。
- **工程持久化**：纯 C++17 JSON 序列化、UTF-8 路径原子写入、`.bak` 自动备份与 `.rwrecovery` 崩溃恢复快照。

### 2. 路径引擎与列车时刻表
- **确定性寻路与路径编辑**：无权重 BFS 最短路与 Yen 前 K 候选路径、`RouteService` 跨线拼接与最长公共子序列 `occurrenceId` 稳定对齐、支持多途经点与折返环线。
- **列车与种别体系**：最多两层 `TrainType` 继承、自定义车次号段（`TrainNumberRange`）与批量生成、基底模板车次与衍生子车次偏移同步、可折叠车次树。
- **高效制表与日式车站时刻表**：到站自动按默认停站时长补全非末站出发时刻、停站转通过自动沿用到达时刻、草稿手动保存与未保存退出确认，以及日式「駅時刻表」视图（种别简称、继承标志色、点击跳转）。

### 3. 列车排图与运行图工作台（Scheduling Workbench）
- **独立双工作台切换**：支持按逻辑线路、列车径路或自定义起终点建轴；支持复线对向隐藏/显示与双向单线强制显示控制、一键倒置。
- **交互式运行图编辑**：支持单站定制排图、无时刻通过站按区间基准运行时分权重线性插值绘线、运行线画布直接拖拽微调、多套 `DiagramConfig` 配置持久化管理及运行图 PNG 导出。

### 4. 导入与高阶辅助排图
- **OuDiaSecond (`.oud2`) 导入**：多文件路网拓扑自动拼接与车次跨线融合导入。
- **NIMBY Rails 截图 OCR 导入**：集成 OCR 检测/识别客户端、时刻表解析与车站模糊匹配校对导入。
- **排图分析工具**：区间基准运行时间统计校准、全网追踪/占有冲突检查、单线交会与待避分析。

---

## 目录分层与工程结构

项目遵循严格的分层隔离原则（核心与业务逻辑层零 Qt 依赖）：

- `src/core/` (`railweave_core`)：核心数据模型、四级工程校验、纯 C++17 JSON 解析与原子持久化。
- `src/logic/` (`railweave_logic`)：BFS/Yen 寻路、径路服务、时间工具、时刻表与运行图计算、冲突与交会分析、OCR 文本匹配。
- `src/app/` (`railweave_app`)：撤销/重做命令栈（`EditorCommand` / `MacroCommand`）、`ProjectSession` 会话管理与排版格式化。
- `src/import/` (`railweave_import`)：`.oud2` 解析器、多文件路网拼接与跨线列车合成。
- `src/gui/` (`railweave_gui` & `RailWeave`)：Qt6 Widgets 图形视图、属性抽屉、排图工作台与导入/分析对话框。
- `tests/`：覆盖全部 13 个 CTest 自动化测试套件。

---

## 构建与运行

### 环境要求
- 支持 **C++17** 的编译器（Windows 下已在 MinGW GCC 13.1 验证，开启 `-Wall -Wextra -Wpedantic` 零警告）
- **CMake** >= 3.16
- **Qt 6** (`Core`, `Gui`, `Widgets`, `Network`)

### 编译与测试（Windows PowerShell 示例）

```powershell
# 配置工程
cmake -S . -B build -G Ninja

# 编译全部目标与测试
cmake --build build -j 8

# 运行全部自动化测试
ctest --test-dir build --timeout 45 --output-on-failure
```

### 可选：OCR 推理权重说明
- 为控制仓库体积，`.gitignore` 已忽略大于 50MB 的 `*.pdiparams` OCR 模型权重文件。若需本地启用外部截图 OCR，请将 PaddleOCR 检测/识别模型权重（`det/inference.pdiparams` 与 `rec/inference.pdiparams`）放入 `src/ocr/models/` 对应目录并配置 Python OCR 环境，或在界面中直接导入/粘贴识别文本。
