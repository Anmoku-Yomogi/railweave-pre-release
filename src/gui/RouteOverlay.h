#pragma once

#include "core/Data.h"

#include <QColor>
#include <QPainterPath>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QString>
#include <cstddef>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

class QGraphicsObject;
class QGraphicsScene;

namespace railweave::gui {

/// 纯视觉路径叠加层：在 QGraphicsScene 上沿真实轨道绘制列车运行路径与精简端点徽标，不修改任何模型或布局数据。
class RouteOverlay {
public:
    using SectionPathResolver = std::function<std::optional<QPainterPath>(const core::SectionID&)>;

    explicit RouteOverlay(QGraphicsScene* scene);
    ~RouteOverlay();

    RouteOverlay(const RouteOverlay&) = delete;
    RouteOverlay& operator=(const RouteOverlay&) = delete;

    void setRoute(const core::ProjectDocument& doc,
                  const core::NetworkLayout& layout,
                  const core::TrainRoute& route,
                  const QColor& color = QColor("#2563EB"),
                  const std::vector<bool>* autoFilled = nullptr,
                  const std::vector<std::size_t>* turnbackIndices = nullptr,
                  SectionPathResolver pathResolver = nullptr,
                  bool draftPreviewMode = false);

    void clear();

    /// 高亮指定 occurrenceId 对应的车站徽标。
    void focusOccurrence(const core::OccurrenceID& occId);

    bool isEmpty() const;
    std::size_t hiddenStationCount() const { return hiddenStationCount_; }
    std::size_t badgeCount() const { return badgeCount_; }
    const std::vector<QString>& badgeLabels() const { return badgeLabels_; }
    QRectF boundingRect() const { return bounds_; }

private:
    class BadgeItem;

    struct OccurrenceMeta {
        QPointF pos;
        int orderNumber = 0;
        bool isTurnback = false;
        bool isAutoFilled = false;
    };

    QPointer<QGraphicsScene> scene_;
    std::vector<QPointer<QGraphicsObject>> items_;
    std::unordered_map<core::OccurrenceID, QPointer<BadgeItem>> badgeByOccurrence_;
    std::unordered_map<core::OccurrenceID, OccurrenceMeta> occurrenceMetaById_;
    QPointer<BadgeItem> focusedTempBadge_;
    QColor currentColor_{QStringLiteral("#2563EB")};
    core::OccurrenceID focusedOccurrenceId_;
    std::size_t hiddenStationCount_ = 0;
    std::size_t badgeCount_ = 0;
    std::vector<QString> badgeLabels_;
    QRectF bounds_;
};

}  // namespace railweave::gui
