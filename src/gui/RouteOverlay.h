#pragma once

#include "core/Data.h"

#include <QColor>
#include <QPointer>
#include <QRectF>
#include <cstddef>
#include <unordered_map>
#include <vector>

class QGraphicsObject;
class QGraphicsScene;

namespace railweave::gui {

/// 纯视觉路径叠加层：在 QGraphicsScene 上绘制列车运行路径、方向箭头与站序徽标，不修改任何模型或布局数据。
class RouteOverlay {
public:
    explicit RouteOverlay(QGraphicsScene* scene);
    ~RouteOverlay();

    RouteOverlay(const RouteOverlay&) = delete;
    RouteOverlay& operator=(const RouteOverlay&) = delete;

    void setRoute(const core::ProjectDocument& doc,
                  const core::NetworkLayout& layout,
                  const core::TrainRoute& route,
                  const QColor& color = QColor("#2563EB"),
                  const std::vector<bool>* autoFilled = nullptr,
                  const std::vector<std::size_t>* turnbackIndices = nullptr);

    void clear();

    /// 高亮指定 occurrenceId 对应的车站徽标。
    void focusOccurrence(const core::OccurrenceID& occId);

    bool isEmpty() const;
    std::size_t hiddenStationCount() const { return hiddenStationCount_; }
    QRectF boundingRect() const { return bounds_; }

private:
    class BadgeItem;

    QPointer<QGraphicsScene> scene_;
    std::vector<QPointer<QGraphicsObject>> items_;
    std::unordered_map<core::OccurrenceID, QPointer<BadgeItem>> badgeByOccurrence_;
    core::OccurrenceID focusedOccurrenceId_;
    std::size_t hiddenStationCount_ = 0;
    QRectF bounds_;
};

}  // namespace railweave::gui
