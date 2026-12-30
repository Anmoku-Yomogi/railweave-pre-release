#pragma once

#include "core/Data.h"

#include <QColor>
#include <QIcon>
#include <QMenu>
#include <QPointF>
#include <QString>
#include <string>

class QComboBox;
class QKeyEvent;
class QMouseEvent;
class QTableWidget;

namespace topodia::gui {

/// 一次插入一批车站，保留可搜索下拉框及其补全器绑定的同一个模型。
void appendStationRows(QComboBox* combo, const std::vector<const core::Station*>& stations,
                       const core::StationLevelConfig& levels);

/// RAII 布尔防重入守卫（离开作用域自动恢复原值）。
class ScopedBoolGuard {
public:
    explicit ScopedBoolGuard(bool& flag) : flag_(flag), prev_(flag) { flag_ = true; }
    ~ScopedBoolGuard() { flag_ = prev_; }

    ScopedBoolGuard(const ScopedBoolGuard&) = delete;
    ScopedBoolGuard& operator=(const ScopedBoolGuard&) = delete;

private:
    bool& flag_;
    bool prev_;
};

/// 支持标记为 `stayOpen` 属性的菜单项在触发后保持菜单展开。
class StayOpenMenu final : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
};

/// 常用文件对话框过滤器常量。
struct GuiFileFilters {
    static QString kProjectOpen();
    static QString kProjectSave();
    static QString kNimbySave();
    static QString kPngImage();
};

/// 生成圆角纯色色块图标（常用于列车种别、逻辑线路等下拉框/树节点）。
QIcon makeColorSwatchIcon(const QColor& color, int sizePx = 12);

/// 格式化车站显示名称（找不到回退为 ID，可选为信号场追加 `[信]` 前缀）。
QString formatStationLabel(const core::RailwayNetwork& net,
                           const core::StationID& id,
                           bool tagSignalBox = false);

/// 格式化区间显示名称（可选附加所属 SectionNet 名称）。
QString formatSectionLabel(const core::RailwayNetwork& net,
                           const core::SectionID& id,
                           bool includeSectionNet = true);

/// 格式化列车标签（车次号 + 列车名或起讫站 + 模板标记）。
QString formatTrainLabel(const core::ProjectDocument& doc,
                         const core::Train& tr,
                         bool includeRouteFallback = false);

/// 将运行时长格式化为 `HH:MM:SS`。
QString formatDurationHms(core::Duration dur);

/// 拆分车次号的前缀与末尾数字（含前导零宽度）。
void splitTrainNumberPrefix(const QString& src,
                            QString& prefixOut,
                            int& numberOut,
                            int& widthOut);

/// 按前缀、序号与固定数字宽度拼装车次号。
QString formatTrainNumberWithSeq(const QString& prefix, int num, int width);

/// 计算从点 a 指向点 b 的单位左侧法向量（零长度时回退为 (0, -1)）。
QPointF unitNormal(const QPointF& a, const QPointF& b);

/// 按 SectionNet ID 生成稳定的确定性调色板颜色。
QColor deterministicNetColor(const std::string& netId);

/// 为常用只读行选表格应用统一基础配置（禁编辑、整行单选、斑马纹、隐藏行号头）。
void configureStandardTable(QTableWidget* table);

}  // namespace topodia::gui
