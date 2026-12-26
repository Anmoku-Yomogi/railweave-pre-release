#include "gui/LineTimetableWidget.h"
#include "gui/DiagramCanvasWidget.h"
#include <QApplication>
#include <QCheckBox>
#include <QScopedValueRollback>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QToolBar>
#include <QToolTip>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <unordered_set>

namespace railweave::gui {
using M = LineTimetableModel;
using P = LinePreferences;
namespace {
static void centered(QPainter* p, QRect r, const QString& text) {
    p->drawText(r, Qt::AlignCenter, p->fontMetrics().elidedText(text, Qt::ElideRight, r.width()));
}
static void divider(QPainter* p, QRect r, bool last) {
    p->fillRect(r.left(), r.bottom() - int(last), r.width(), last ? 2 : 1,
                QColor(last ? "#94A3B8" : "#E2E8F0"));
}
constexpr int kAddSlotWidth = 78;

class TrainHeaderView final : public QHeaderView {
public:
    explicit TrainHeaderView(QWidget* parent, std::function<void()> onAddClicked = {})
        : QHeaderView(Qt::Horizontal, parent), onAddClicked_(std::move(onAddClicked)) {
        setFixedHeight(41);
        setMouseTracking(true);
    }

    void setHasValidAxis(bool valid) {
        if (hasValidAxis_ == valid) return;
        hasValidAxis_ = valid;
        viewport()->update();
    }

    QRect addSlotRect() const {
        const int x = length() - offset();
        return QRect(x, 0, kAddSlotWidth, height());
    }

    void paintEvent(QPaintEvent* event) override {
        QHeaderView::paintEvent(event);
        QPainter p(viewport());
        p.save();
        const QRect slot = addSlotRect();
        p.fillRect(slot, Qt::white);
        p.setPen(QPen(QColor("#CBD5E1"), 1.5));
        p.drawLine(slot.bottomLeft(), slot.bottomRight());

        const QRect card = slot.adjusted(4, 5, -4, -6);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor bg = !hasValidAxis_
                              ? QColor("#F1F5F9")
                              : (hoverAdd_ ? QColor("#FFE9EE") : QColor("#F8FAFC"));
        const QColor border = !hasValidAxis_
                                  ? QColor("#E2E8F0")
                                  : (hoverAdd_ ? QColor("#E60033") : QColor("#CBD5E1"));
        const QColor textCol = !hasValidAxis_
                                   ? QColor("#94A3B8")
                                   : (hoverAdd_ ? QColor("#E60033") : QColor("#475569"));
        p.setBrush(bg);
        QPen pen(border, 1.2, Qt::DashLine);
        p.setPen(pen);
        p.drawRoundedRect(card, 4, 4);

        auto f = QApplication::font();
        f.setPixelSize(11);
        f.setBold(hasValidAxis_ && hoverAdd_);
        p.setFont(f);
        p.setPen(textCol);
        p.drawText(card, Qt::AlignCenter, QStringLiteral("+ 新增车次"));
        p.restore();
    }

    void paintSection(QPainter* p, const QRect& r, int n) const override {
        auto& col = static_cast<M*>(model())->column(n);
        QColor color(QString::fromStdString(col.colorHex));
        if (!color.isValid())
            color = QColor("#64748B");
        p->save();
        p->setClipRect(r, Qt::IntersectClip);
        p->fillRect(r, Qt::white);
        p->fillRect(r.x(), r.y(), r.width(), 3, color);
        p->fillRect(r.right(), r.top(), 1, r.height(), QColor("#94A3B8"));
        auto f = QApplication::font();
        f.setPixelSize(13);
        f.setBold(true);
        p->setFont(f);
        p->setPen(QColor("#0F172A"));
        centered(p, QRect(r.x() + 6, r.y() + 3, r.width() - 12, 19), QString::fromStdString(col.trainNumber));
        f.setBold(false);
        f.setPixelSize(11);
        p->setFont(f);
        p->setPen(color.lightness() > 125 || color.green() > 145 ? QColor("#64748B") : color);
        centered(p, QRect(r.x() + 2, r.y() + 21, r.width() - 4, 17),
                 QString::fromStdString(col.trainTypeDiaName));
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(QPen(QColor("#94A3B8"), 1.1));
        QPoint tip(r.right() - (col.isOppositeDirection ? 7 : 2), r.top() + 7);
        int dx = col.isOppositeDirection ? 4 : -4;
        p->drawLine(tip, tip + QPoint(dx, 4));
        p->drawLine(tip, tip + QPoint(dx, 0));
        p->drawLine(tip, tip + QPoint(0, 4));
        p->setPen(QPen(QColor("#CBD5E1"), 1.5));
        p->drawLine(r.bottomLeft(), r.bottomRight());
        p->restore();
    }

protected:
    bool viewportEvent(QEvent* event) override {
        if (event->type() == QEvent::ToolTip) {
            auto* he = static_cast<QHelpEvent*>(event);
            const QRect slot = addSlotRect();
            if (slot.contains(he->pos())) {
                QToolTip::showText(
                    he->globalPos(),
                    hasValidAxis_
                        ? QStringLiteral("点击沿当前方向快速新增一列空车次；右键可选择对向方向")
                        : QStringLiteral("请先在线路图构建逻辑线路后再新增车次"),
                    this, slot);
                return true;
            }
        }
        return QHeaderView::viewportEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* e) override {
        const bool inAdd = addSlotRect().contains(e->pos());
        if (hoverAdd_ != inAdd) {
            hoverAdd_ = inAdd;
            if (hoverAdd_) {
                setCursor(Qt::PointingHandCursor);
            } else {
                unsetCursor();
            }
            viewport()->update();
        }
        QHeaderView::mouseMoveEvent(e);
    }

    void leaveEvent(QEvent* e) override {
        if (hoverAdd_) {
            hoverAdd_ = false;
            unsetCursor();
            viewport()->update();
        }
        QHeaderView::leaveEvent(e);
    }

    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && addSlotRect().contains(e->pos())) {
            e->accept();
            if (onAddClicked_) {
                onAddClicked_();
            }
            return;
        }
        QHeaderView::mousePressEvent(e);
    }

private:
    std::function<void()> onAddClicked_;
    bool hoverAdd_ = false;
    bool hasValidAxis_ = false;
};
class StationHeaderView final : public QHeaderView {
    int hover = -1;
    void mouseMoveEvent(QMouseEvent* e) override {
        int n = logicalIndexAt(e->pos());
        if (hover != n) {
            hover = n;
            viewport()->update();
        }
        QHeaderView::mouseMoveEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        hover = -1;
        viewport()->update();
        QHeaderView::leaveEvent(e);
    }

public:
    explicit StationHeaderView(QWidget* parent) : QHeaderView(Qt::Vertical, parent) {
        setMouseTracking(true);
        setFixedWidth(118);
    }
    void paintSection(QPainter* p, const QRect& r, int n) const override {
        auto m = static_cast<M*>(model());
        auto [i, field] = m->row(n);
        auto text = m->headerData(n, Qt::Vertical).toString();
        p->save();
        p->setClipRect(r, Qt::IntersectClip);
        auto font = QApplication::font();
        font.setPixelSize(11);
        p->setFont(font);
        p->setPen(QColor("#64748B"));
        if (i < 0) {
            p->fillRect(r, QColor("#F1F5F9"));
            centered(p, r, text);
            divider(p, r, m->isMetadataRow(n) && !m->isMetadataRow(n + 1));
        } else {
            p->fillRect(r, Qt::white);
            auto span = m->stationRowSpan(n);
            QRect full(r.left(), r.top() - span.offset * r.height(), r.width(), r.height() * span.rowCount);
            const auto& station = m->stations()[i];
            if (station.isDepot) p->fillRect(r, QColor("#E5EEF5"));
            if (!station.isSignalBox) {
                p->setPen(QColor("#94A3B8"));
                centered(p, QRect(r.right() - 17, r.y(), 18, r.height()), field == M::Arrival ? "到" : "发");
                bool open = m->headerData(n, Qt::Vertical, M::Unfolded).toBool();
                if (open || (hover >= span.firstRow && hover < span.firstRow + span.rowCount)) {
                    p->setRenderHint(QPainter::Antialiasing);
                    p->setPen(QPen(QColor("#64748B"), 1.2));
                    QPoint c(full.left() + 7, full.center().y());
                    QPolygon arrow =
                        open ? QPolygon{{-3, -2}, {0, 1}, {3, -2}} : QPolygon{{-2, -3}, {1, 0}, {-2, 3}};
                    p->drawPolyline(arrow.translated(c));
                }
            }
            font.setPixelSize(13);
            font.setBold(station.level >= 5);
            p->setFont(font);
            p->setPen(QColor(station.isSignalBox ? "#078B94" : station.level >= 5 ? "#0F172A" : "#334155"));
            centered(p, full.adjusted(12, 0, -18, 0), text);
            bool inner = span.offset + 1 < span.rowCount;
            p->fillRect(inner ? r.right() - 17 : r.left(), r.bottom(), inner ? 18 : r.width(), 1,
                        QColor(inner ? "#F1F5F9" : "#CBD5E1"));
        }
        p->fillRect(r.right(), r.top(), 1, r.height(), QColor("#CBD5E1"));
        p->restore();
    }
};
static void drawTime(QPainter* p, QRect r, QString text, bool seconds, bool selected) {
    p->setRenderHint(QPainter::Antialiasing);
    auto ink = p->pen().color();
    QPointF c = QRectF(r).center();
    if (text == "||") {
        ink.setAlpha(150);
        p->setPen(QPen(ink, 1.2));
        for (double dx : {-1.75, 1.75})
            p->drawLine(c + QPointF(dx, -r.height() * .31), c + QPointF(dx, r.height() * .31));
        return;
    }
    if (text == QStringLiteral("〇")) {
        p->setBrush(Qt::NoBrush);
        p->setPen(QPen(ink, 1.25));
        p->drawEllipse(c, 4.0, 4.0);
        return;
    }
    if (text == "=" || text == "…") {
        p->setPen(Qt::NoPen);
        const bool isUnrun = (text == "=");
        p->setBrush(isUnrun && !selected ? QColor(148, 163, 184, 180) : ink);
        int count = isUnrun ? 2 : 3;
        double radius = isUnrun && !selected ? 1.05 : 1.1;
        for (int i = 0; i < count; ++i)
            p->drawEllipse(c + QPointF(4 * i - 2 * (count - 1), 0), radius, radius);
        return;
    }
    bool pass = text.startsWith("ㇾ");
    if (pass)
        text.remove(0, 1);
    auto tiny = p->font();
    tiny.setPixelSize(9);
    QString suffix = seconds ? text.right(2) : QString{};
    text.chop(suffix.size());
    int extra = (pass ? 7 : 0) + QFontMetrics(tiny).horizontalAdvance(suffix);
    text = p->fontMetrics().elidedText(text, Qt::ElideRight, r.width() - extra);
    int width = p->fontMetrics().horizontalAdvance(text);
    int start = r.left() + (r.width() - width - extra) / 2;
    if (pass) {
        double y = c.y(), h = r.height() * .28;
        p->setPen(QPen(ink, 1.25));
        p->drawPolyline(QPolygonF{{start + 1., y - h}, {start + 1., y + h}, {start + 6., y + h * .18}});
        start += 7;
    }
    p->drawText(QRect(start, r.top(), width, r.height()), Qt::AlignCenter, text);
    if (seconds) {
        p->setFont(tiny);
        p->drawText(r.adjusted(start + width - r.left(), -3, 0, -3), Qt::AlignLeft | Qt::AlignVCenter,
                    suffix);
    }
}
class Cells : public QStyledItemDelegate {
    LineTimetableWidget* owner;

public:
    explicit Cells(LineTimetableWidget* w) : QStyledItemDelegate(w), owner(w) {}
    void paint(QPainter* p, const QStyleOptionViewItem& o, const QModelIndex& x) const override {
        auto m = owner->model();
        auto current = owner->view()->currentIndex();
        auto r = o.rect;
        int n = x.row();
        auto i = m->row(n).station;
        bool selected = o.state & QStyle::State_Selected;
        p->save();
        p->setClipRect(r, Qt::IntersectClip);
        p->fillRect(r, QColor(i < 0 ? "#F8FAFC" : "#FFFFFF"));
        if (x.data(M::Missing).toBool())
            p->fillRect(r, QColor(254, 160, 45, 65));
        if (selected)
            p->fillRect(r, o.palette.highlight());
        else if (x.data(M::DragPreview).toBool()) {
            p->fillRect(r, QColor(59, 130, 246, 42));
            p->fillRect(QRect(r.topLeft(), QSize(2, r.height())), QColor("#2563EB"));
        }
        auto font = i < 0 ? QApplication::font() : o.font;
        font.setPixelSize(i < 0 ? 11 : 13);
        p->setFont(font);
        QColor ink = selected ? o.palette.highlightedText().color() : QColor("#64748B");
        if (i >= 0 && !selected) {
            ink = QColor(QString::fromStdString(m->column(x.column()).colorHex));
            if (!ink.isValid()) {
                ink = QColor("#334155");
            } else {
                const int gray = qGray(ink.rgb());
                const int light = ink.lightness();
                if (gray > 135 || light > 135) {
                    const int factor = std::max(125, std::max(gray, light) * 100 / 115);
                    ink = ink.darker(factor);
                }
            }
        }
        p->setPen(ink);
        bool unrun = false;
        if (i < 0) {
            centered(p, r.adjusted(2, 0, -2, 0), x.data().toString());
            divider(p, r, m->isMetadataRow(n) && !m->isMetadataRow(n + 1));
        } else {
            const auto& cells = m->column(x.column()).cells;
            unrun = (i < int(cells.size()) && cells[i].stopType == core::StopType::None);
            int w = unrun ? 0 : owner->trackStripWidth();
            auto span = m->stationRowSpan(n);
            if (w) {
                if (m->stationShowsTrack(i)) {
                    font.setPixelSize(11);
                    p->setFont(font);
                    centered(
                        p, QRect(r.left(), r.top() - span.offset * r.height(), w, span.rowCount * r.height()),
                        x.data(M::TrackShort).toString());
                    font.setPixelSize(13);
                    p->setFont(font);
                }
                p->fillRect(r.left() + w - 1, r.top(), 1, r.height(), QColor("#E2E8F0"));
            }
            bool inner = span.offset + 1 < span.rowCount;
            auto time = r.adjusted(w, 0, 0, 0);
            divider(p, inner ? time : r, false);
            drawTime(p, time, x.data().toString(), x.data(M::Seconds).toBool(), selected);
        }
        p->fillRect(r.right(), r.top(), 1, r.height(), QColor("#94A3B8"));
        if (current == x) {
            p->setBrush(Qt::NoBrush);
            p->setPen(QPen(QColor("#E60033"), 1));
            int inset = (i < 0 || unrun) ? 0 : owner->trackStripWidth();
            p->drawRect(r.adjusted(inset, 0, -1, -1));
        }
        p->setPen(Qt::NoPen);
        if (x.data(M::Dot).toBool()) {
            p->setBrush(QColor(120, 135, 155, 150));
            p->drawEllipse(r.bottomRight() - QPoint(5, 4), 2, 2);
        }
        if (!x.data(M::Conflict).toString().isEmpty()) {
            p->setBrush(QColor("#ee482d"));
            auto corner = r.topRight();
            p->drawPolygon(QPolygon{corner, corner - QPoint(9, 0), corner + QPoint(0, 9)});
        }
        p->restore();
    }
};
class Grid : public QTableView {
public:
    explicit Grid(LineTimetableWidget* owner) : QTableView(owner), owner_(owner) {}
    LineTimetableWidget* const owner_;
    int clickX = -1;

    void syncHorizontalScrollRange() {
        if (!horizontalHeader() || horizontalHeader()->isHidden()) return;
        const int viewW = viewport() ? viewport()->width() : 0;
        if (viewW <= 0) return;
        const int maxScroll = std::max(0, horizontalHeader()->length() + kAddSlotWidth - viewW);
        if (auto* sb = horizontalScrollBar()) {
            sb->setPageStep(viewW);
            sb->setRange(0, maxScroll);
        }
    }

    void updateGeometries() override {
        QTableView::updateGeometries();
        syncHorizontalScrollRange();
    }

    void paintEvent(QPaintEvent* event) override {
        QTableView::paintEvent(event);
        if (model() && model()->columnCount() == 0 && viewport()) {
            const bool hasValidAxis = static_cast<M*>(model())->stations().size() >= 2;
            QPainter p(viewport());
            p.save();
            auto f = QApplication::font();
            f.setPixelSize(12);
            p.setFont(f);
            p.setPen(QColor("#94A3B8"));
            const QRect hintRect(8, 12, std::max(0, viewport()->width() - 16), 28);
            p.drawText(hintRect, Qt::AlignCenter,
                       hasValidAxis
                           ? QStringLiteral("点击上方「+ 新增车次」或右键快速添加列车")
                           : QStringLiteral("需先在线路图构建逻辑线路，才能在此新增车次"));
            p.restore();
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override {
        clickX = event->pos().x();
        QTableView::mouseDoubleClickEvent(event);
        clickX = -1;
    }
    bool event(QEvent* e) override {
        if ((e->type() == QEvent::KeyPress || e->type() == QEvent::ShortcutOverride) &&
            !findChild<QLineEdit*>("axisTimeEditor")) {
            auto k = static_cast<QKeyEvent*>(e);
            int key = k->key();
            bool tab = key == Qt::Key_Tab || key == Qt::Key_Backtab;
            if (tab || key == Qt::Key_F2 || key == Qt::Key_Return || key == Qt::Key_Enter ||
                k->matches(QKeySequence::Copy) || k->matches(QKeySequence::Paste)) {
                e->accept();
                if (e->type() == QEvent::ShortcutOverride)
                    return true;
                auto x = currentIndex();
                if (k->matches(QKeySequence::Copy)) {
                    auto* m = static_cast<M*>(model());
                    const auto selected = selectionModel()->selectedIndexes();
                    QApplication::clipboard()->setText(m->tsv(selected));
                    if (!selected.isEmpty() && !selectionModel()->isSelected(x)) x = selected.front();
                    if (x.isValid() && !m->column(x.column()).trainId.empty())
                        emit owner_->copyTrainRequested(m->column(x.column()).trainId);
                } else if (k->matches(QKeySequence::Paste)) {
                    emit owner_->pasteTrainRequested();
                } else if (x.isValid() && tab) {
                    int n = model()->columnCount();
                    int step = key == Qt::Key_Backtab || k->modifiers().testFlag(Qt::ShiftModifier) ? -1 : 1;
                    auto* m = static_cast<M*>(model());
                    for (int j = 1; j <= n; ++j) {
                        int col = (x.column() + n + j * step) % n;
                        if (isColumnHidden(col)) continue;
                        const auto& cells = m->column(col).cells;
                        for (int offset = 0; offset < m->rowCount(); ++offset) {
                            int row = (x.row() + offset) % m->rowCount();
                            auto info = m->row(row);
                            if (isRowHidden(row) || info.station < 0 || info.station >= int(cells.size())) continue;
                            auto target = m->index(row, col);
                            const auto& cell = cells[info.station];
                            if (cell.stopType != core::StopType::Stop || cell.occurrenceId.empty() ||
                                target.data(M::SignalBox).toBool()) continue;
                            if ((info.field == M::Arrival && !cell.arrival && !target.data(M::Missing).toBool()) ||
                                (info.field == M::Departure && !cell.departure && !target.data(M::Missing).toBool()))
                                continue;
                            setCurrentIndex(target);
                            return true;
                        }
                    }
                } else if (x.isValid())
                    emit doubleClicked(x);
                return true;
            }
        }
        return QTableView::event(e);
    }
};
} // namespace
LineTimetableWidget::LineTimetableWidget(DiagramCanvasWidget* c, QWidget* parent)
    : QWidget(parent), canvas(c), table(new Grid(this)), m(new M(this)) {
    state.prefs = AppSettings::instance().linePreferences();
    state.density = state.prefs.normal;
    auto box = new QVBoxLayout(this);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(1);
    auto bar = new QToolBar(this);
    auto options = new QToolBar(this);
    for (auto b : {bar, options}) {
        b->setStyleSheet("QToolBar { spacing: 2px; padding: 0; border: none; background: #F8FAFC; }"
                         "QToolButton, QComboBox { padding: 1px 4px; margin: 0; height: 20px; }"
                         "QToolButton:checked { color: #E60033; background: #FFE9EE; }");
    }
    box->addWidget(bar);
    box->addWidget(options);
    box->addWidget(table, 1);
    auto combo = [](QToolBar* b, const char* name, QStringList items, int index) {
        auto cb = new QComboBox(b);
        cb->setObjectName(name);
        cb->addItems(items);
        cb->setCurrentIndex(index);
        b->addWidget(cb);
        return cb;
    };
    pinnedOnlyCheck = new QCheckBox(bar);
    pinnedOnlyCheck->setObjectName("linePinnedOnly");
    pinnedOnlyAction = bar->addWidget(pinnedOnlyCheck);
    pinnedOnlyAction->setVisible(false);
    connect(pinnedOnlyCheck, &QCheckBox::toggled, this, [this](bool checked) {
        state.filter.pinnedOnly = checked;
        updateView();
    });
    clearPinnedAction = bar->addAction("清除高亮", this, &LineTimetableWidget::clearPinnedRequested);
    clearPinnedAction->setObjectName("lineClearPinned");
    clearPinnedAction->setVisible(false);

    direction = combo(bar, "lineDirection", {"全部", "正向", "反向"}, 0);
    connect(direction, &QComboBox::currentIndexChanged, this, [this](int i) {
        state.filter.direction = i;
        updateView();
    });
    bar->addAction("筛选…", this, &LineTimetableWidget::filters);
    syncSelection = new QCheckBox("与运行图同步", bar);
    syncSelection->setObjectName("lineSyncWithDiagram");
    syncSelection->setToolTip(QStringLiteral("勾选后，点击右侧运行图上的运行线或停站线时，左侧时刻表自动精准跳转到对应的车次与车站格"));
    syncSelection->setChecked(state.prefs.syncWithDiagram);
    bar->addWidget(syncSelection);
    stationAlignCheck = new QCheckBox(QStringLiteral("站序对齐"), bar);
    stationAlignCheck->setObjectName("lineStationAlign");
    stationAlignCheck->setToolTip(QStringLiteral("开启后将右侧运行图站序与左侧时刻表逐行对齐并同步纵向滚动；关闭后恢复比例纵轴"));
    stationAlignCheck->setChecked(false);
    bar->addWidget(stationAlignCheck);
    connect(stationAlignCheck, &QCheckBox::toggled, this, [this](bool enabled) {
        if (!enabled) syncStationAlignment();
        emit stationAlignToggled(enabled);
        if (enabled && stationAlignEnabled()) syncStationAlignment();
    });
    connect(syncSelection, &QCheckBox::toggled, this, [this](bool enabled) {
        state.prefs.syncWithDiagram = enabled;
        emit syncWithDiagramToggled(enabled);
        AppSettings::instance().setLinePreferences(state.prefs);
    });
    density = combo(bar, "lineDensity", {"紧凑", "标准", "详细"}, state.density);
    connect(density, &QComboBox::currentIndexChanged, this, [this](int i) {
        state.prefs.normal = state.prefs.maximized = P::Density(i);
        updateView(true);
    });
    auto toggle = [this] {
        state.expanded = !state.expanded;
        updateView();
    };
    auto details = bar->addAction("列车信息", this, toggle);
    details->setObjectName("lineDetails");
    details->setCheckable(true);
    details->setChecked(state.expanded);
    details->setToolTip("点击展开或收起号段、列车名和起讫站");
    bar->addAction("图例", this,
                   [this] {
                       QMessageBox::information(
                           this, "线路时刻表图例",
                           "文字 / 日式符号\n通 / ㇾ　通过\n— / ‥　未运行或不适用\n— / ||　经由他线（中间绕行）\n停? / …　缺少必要时刻\n〇　终着\n小圆点　到发时刻不同\n红角标　运行冲突");
                   })
        ->setObjectName("lineLegend");
    mode = combo(options, "lineMode", {"自动选择", "只到", "只发", "自定义"}, state.prefs.mode);
    connect(mode, &QComboBox::currentIndexChanged, this, [this](int i) {
        state.prefs.mode = P::Mode(i);
        state.unfolded.clear();
        updateView(true);
    });
    options->addAction("自动规则…", this, &LineTimetableWidget::rules);
    auto check = [options](const char* name, const char* title, bool value) {
        auto cb = new QCheckBox(title, options);
        cb->setObjectName(name);
        cb->setChecked(value);
        options->addWidget(cb);
        return cb;
    };
    connect(check("lineTracks", "显示股道/站台", state.prefs.tracks), &QCheckBox::toggled, this,
            [this](bool b) {
                state.prefs.tracks = b;
                updateView(true);
            });
    connect(check("lineSymbols", "日式符号", state.prefs.japanese), &QCheckBox::toggled, this,
            [this](bool b) {
                state.prefs.japanese = b;
                updateView(true);
            });
    table->setObjectName("axisTimetable");
    table->setHorizontalHeader(new TrainHeaderView(table, [this]() {
        emit addEmptyTrainRequested(false);
    }));
    table->setVerticalHeader(new StationHeaderView(table));
    table->setShowGrid(false);
    if (auto corner = table->findChild<QAbstractButton*>(QString{}, Qt::FindDirectChildrenOnly)) {
        auto hintButton = new QPushButton(corner);
        hintButton->setFixedSize(118, 41);
        hintButton->setFlat(true);
        hintButton->setFocusPolicy(Qt::NoFocus);
        hintButton->setStyleSheet(
            "QPushButton { background: #F1F5F9; color: #475569; border: none;"
            " border-bottom: 2px solid #CBD5E1; } QPushButton:hover { color: #E60033; }");
        auto label = [hintButton](bool open) { hintButton->setText(open ? "收起列车信息" : "展开列车信息"); };
        label(details->isChecked());
        connect(details, &QAction::toggled, hintButton, label);
        connect(hintButton, &QPushButton::clicked, details, &QAction::trigger);
    }
    table->setModel(m);
    table->setItemDelegate(new Cells(this));
    table->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setTabKeyNavigation(false);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->viewport()->installEventFilter(this);
    auto* scroll = table->verticalScrollBar();
    auto refreshAlignment = [this] {
        if (stationAlignEnabled()) syncStationAlignment();
    };
    connect(scroll, &QScrollBar::valueChanged, this, refreshAlignment);
    connect(scroll, &QScrollBar::rangeChanged, this, refreshAlignment);
    if (canvas) {
        canvas->installEventFilter(this);
        auto scrollTo = [this, scroll](int value) {
            if (syncingAlignScroll || !stationAlignEnabled()) return;
            QScopedValueRollback<bool> guard(syncingAlignScroll, true);
            scroll->setValue(std::clamp(value, scroll->minimum(), scroll->maximum()));
        };
        connect(canvas, &DiagramCanvasWidget::alignedVerticalScrollRequested, this, scrollTo);
        connect(canvas, &DiagramCanvasWidget::alignedVerticalWheelRequested, this,
                [scroll, scrollTo](int delta) { scrollTo(scroll->value() + delta); });
    }
    for (auto h : {table->horizontalHeader(), table->verticalHeader()}) {
        h->setSectionResizeMode(QHeaderView::Fixed);
        h->setMinimumSectionSize(16);
        h->setSectionsClickable(true);
        h->setHighlightSections(false);
    }
    auto hHeader = table->horizontalHeader();
    hHeader->installEventFilter(this);
    hHeader->viewport()->installEventFilter(this);
    installEventFilter(this);
    connect(hHeader, &QHeaderView::sectionClicked, this, [this](int col) {
        table->setFocus();
        table->selectColumn(col);
    });
    connect(hHeader, &QHeaderView::geometriesChanged, table, [this] {
        static_cast<Grid*>(table)->syncHorizontalScrollRange();
        table->horizontalHeader()->viewport()->update();
    });
    connect(table->horizontalScrollBar(), &QScrollBar::valueChanged, table, [this] {
        table->horizontalHeader()->viewport()->update();
    });
    hHeader->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(hHeader, &QHeaderView::customContextMenuRequested, this, [this, hHeader](const QPoint& pos) {
        const int col = hHeader->logicalIndexAt(pos);
        core::TrainID trainId;
        if (col >= 0 && col < m->columnCount()) {
            trainId = m->column(col).trainId;
        }
        emit trainHeaderMenuRequested(trainId, hHeader->mapToGlobal(pos));
    });
    auto v = table->verticalHeader();
    v->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(v, &QHeaderView::customContextMenuRequested, this, &LineTimetableWidget::stationMenu);
    connect(v, &QHeaderView::sectionClicked, this, [this, details](int r) {
        if (m->isMetadataRow(r)) {
            details->trigger();
            return;
        }
        auto id = m->headerData(r, Qt::Vertical, M::StationId).toString();
        if (id.isEmpty() || m->headerData(r, Qt::Vertical, M::SignalBox).toBool())
            return;
        if (!state.unfolded.remove(id))
            state.unfolded.insert(id);
        updateView();
    });
    connect(table, &QTableView::doubleClicked, this, [this](auto x) {
        int pos = static_cast<Grid*>(table)->clickX;
        int left = table->visualRect(x).left();
        bool track = pos >= 0 && pos >= left && pos < left + trackStripWidth() &&
                     m->stationShowsTrack(m->row(x.row()).station) &&
                     !x.data(M::Occurrence).toString().isEmpty();
        emit editRequested(x.row(), x.column(), track);
    });
    auto notifyLocation = [this](const QModelIndex& index) {
        if (restoring || isEditing()) return;
        const auto occ = index.data(M::Occurrence).toString().toStdString();
        if (!index.isValid() || m->row(index.row()).station < 0 || occ.empty()) {
            emit cellLocationSelected({}, {}, {}, 0);
            return;
        }
        const auto row = m->row(index.row());
        emit cellLocationSelected(m->column(index.column()).trainId, occ, m->stations()[row.station].stationId,
                                  row.field == M::Arrival ? 1 : row.field == M::Departure ? 2 : 0);
    };
    connect(table, &QTableView::clicked, this, notifyLocation);
    connect(table->selectionModel(), &QItemSelectionModel::currentChanged, this, notifyLocation);
    connect(syncSelection, &QCheckBox::toggled, this, [this, notifyLocation](bool enabled) {
        if (enabled) notifyLocation(table->currentIndex());
    });
    auto notifySelection = [this](const QModelIndex& index) {
        if (!restoring && !isEditing() && index.isValid())
            emit trainSelectedInTable(m->column(index.column()).trainId);
    };
    connect(table, &QTableView::clicked, this, notifySelection);
    connect(table->selectionModel(), &QItemSelectionModel::currentColumnChanged, this,
            [notifySelection](const QModelIndex& index) {
                if (!(QApplication::mouseButtons() & Qt::LeftButton)) notifySelection(index);
            });
    connect(table->selectionModel(), &QItemSelectionModel::currentChanged, table->viewport(),
            qOverload<>(&QWidget::update));
    auto timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] {
        if (!visibleWindow || isEditing() || !isVisible())
            return;
        auto before = state.filter.window;
        updateWindow();
        if (before != state.filter.window)
            updateView();
    });
    timer->start(250);
}
int LineTimetableWidget::trackStripWidth() const {
    constexpr int widths[] = {18, 20, 22};
    return m->anyStationShowsTrack() ? widths[state.density] : 0;
}
QRect LineTimetableWidget::addTrainPromptRect() const {
    if (auto* hdr = dynamic_cast<TrainHeaderView*>(table->horizontalHeader())) {
        return hdr->addSlotRect();
    }
    return {};
}
void LineTimetableWidget::triggerAddEmptyTrain(bool oppositeDirection) {
    emit addEmptyTrainRequested(oppositeDirection);
}
void LineTimetableWidget::rules() {
    QDialog d(this);
    d.setWindowTitle("自动规则");
    QFormLayout form(&d);
    QComboBox* levels[11];
    for (int i = 0; i <= 10; i++) {
        auto b = levels[i] = new QComboBox(&d);
        b->addItems({"仅发", "仅到", "到发", "隐藏"});
        b->setCurrentIndex(state.prefs.levels[i]);
        form.addRow("Lv." + QString::number(i), b);
    }
    auto buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, &d);
    form.addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &d, [&] {
        for (int i = 0; i <= 10; ++i)
            levels[i]->setCurrentIndex(P{}.levels[i]);
    });
    if (d.exec() != QDialog::Accepted)
        return;
    for (int i = 0; i <= 10; ++i)
        state.prefs.levels[i] = P::Rule(levels[i]->currentIndex());
    updateView(true);
}
void LineTimetableWidget::setStationRule(const QString& id, std::optional<P::Rule> rule) {
    if (rule)
        state.overrides[id] = *rule;
    else
        state.overrides.remove(id);
    state.unfolded.remove(id);
    state.prefs.mode = P::Custom;
    QSignalBlocker block(mode);
    mode->setCurrentIndex(P::Custom);
    updateView(true);
}
void LineTimetableWidget::stationMenu(QPoint pos) {
    auto v = table->verticalHeader();
    int r = v->logicalIndexAt(pos);
    auto id = m->headerData(r, Qt::Vertical, M::StationId).toString();
    QMenu menu(this);
    if (!id.isEmpty() && !m->headerData(r, Qt::Vertical, M::SignalBox).toBool()) {
        menu.addAction("自动", this, [this, id] { setStationRule(id, {}); });
        auto add = [&](QString title, P::Rule rule) {
            menu.addAction(title, this, [this, id, rule] { setStationRule(id, rule); });
        };
        add("仅到", P::Arrive);
        add("仅发", P::Depart);
        add("到发", P::Both);
        add("到发及股道", P::BothTracks);
        add("隐藏", P::Hidden);
    }
    menu.addAction("显示全部隐藏车站", this, [this] {
        for (auto& s : m->stations()) {
            auto id = QString::fromStdString(s.stationId);
            if (state.overrides.value(id, state.prefs.levels[std::clamp(s.level, 0, 10)]) == P::Hidden)
                state.overrides[id] = P::Depart;
        }
        state.prefs.mode = P::Custom;
        QSignalBlocker b(mode);
        mode->setCurrentIndex(P::Custom);
        updateView(true);
    });
    menu.exec(v->mapToGlobal(pos));
}
void LineTimetableWidget::filters() {
    QDialog d(this);
    d.setWindowTitle("线路筛选");
    QFormLayout form(&d);
    auto f = state.filter;
    QComboBox type, via, from, to, period;
    type.addItem("全部");
    for (auto& t : m->trains()) {
        auto name = QString::fromStdString(t.trainTypeDiaName);
        if (type.findData(name) < 0)
            type.addItem(name, name);
    }
    type.setCurrentIndex(std::max(0, type.findData(f.type)));
    form.addRow("车种", &type);
    auto station = [&](QComboBox& cb, QString label, QString id) {
        cb.addItem("不限");
        for (auto& s : m->stations())
            cb.addItem(QString::fromStdString(s.stationName), QString::fromStdString(s.stationId));
        cb.setCurrentIndex(std::max(0, cb.findData(id)));
        form.addRow(label, &cb);
    };
    station(via, "经过", f.via);
    QCheckBox stops("仅停靠");
    stops.setChecked(f.stops);
    form.addRow(&stops);
    station(from, "区段起点", f.from);
    station(to, "区段终点", f.to);
    period.addItems({"全部", "当前运行图可见时段", "自定义"});
    period.setCurrentIndex(visibleWindow ? 1 : f.window ? 2 : 0);
    form.addRow("时段", &period);
    auto format = [](int64_t t) {
        return QString::fromStdString(logic::TimeFormatter::formatServiceTime(
            core::ServiceTime{t}, true, logic::CrossMidnightStyle::Extended24));
    };
    QLineEdit begin(format(f.window ? f.window->first : 0)), end(format(f.window ? f.window->second : 86400));
    form.addRow("自定义开始", &begin);
    form.addRow("自定义结束", &end);
    QCheckBox link("同步到运行图");
    link.setChecked(syncCanvas);
    form.addRow(&link);
    QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    form.addRow(&buttons);
    connect(&buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    connect(&buttons, &QDialogButtonBox::accepted, &d, [&] {
        f.window.reset();
        if (period.currentIndex() == 2) {
            auto a = logic::TimeParser::parseServiceTime(begin.text().toStdString()),
                 b = logic::TimeParser::parseServiceTime(end.text().toStdString());
            if (!a.success || !b.success || a.value.seconds >= b.value.seconds) {
                QMessageBox::warning(&d, "时段", "请输入有效的起止时刻，跨日可用 25:00");
                return;
            }
            f.window = {{a.value.seconds, b.value.seconds}};
        }
        d.accept();
    });
    if (d.exec() != QDialog::Accepted)
        return;
    f.type = type.currentData().toString();
    f.via = via.currentData().toString();
    f.stops = stops.isChecked();
    f.from = from.currentData().toString();
    f.to = to.currentData().toString();
    setFilter(f, link.isChecked(), period.currentIndex() == 1);
}
void LineTimetableWidget::updateWindow() {
    if (visibleWindow)
        state.filter.window = {{canvas->visibleTimeStart().seconds, canvas->visibleTimeEnd().seconds}};
}
void LineTimetableWidget::setPinnedTrains(const std::vector<core::TrainID>& trainIds) {
    QSet<QString> pins;
    for (const auto& id : trainIds)
        pins.insert(QString::fromStdString(id));
    if (pins == state.filter.pinnedTrains)
        return;
    state.filter.pinnedTrains = pins;
    const bool active = !pins.isEmpty();
    pinnedOnlyCheck->setText(QStringLiteral("仅看高亮 (%1)").arg(pins.size()));
    pinnedOnlyAction->setVisible(active);
    clearPinnedAction->setVisible(active);
    if (!active)
        pinnedOnlyCheck->setChecked(false);
    else if (pinnedOnlyEnabled())
        updateView();
}

void LineTimetableWidget::setPinnedOnlyEnabled(bool enabled) {
    if (pinnedOnlyCheck)
        pinnedOnlyCheck->setChecked(enabled && !state.filter.pinnedTrains.isEmpty());
}


void LineTimetableWidget::setFilter(LineFilter f, bool link, bool visible) {
    QSignalBlocker block(direction);
    direction->setCurrentIndex(f.direction);
    f.pinnedTrains = state.filter.pinnedTrains;
    f.pinnedOnly = pinnedOnlyEnabled();
    state.filter = f;
    visibleWindow = visible;
    updateWindow();
    if (syncCanvas && !link && display)
        canvas->setDisplayData(*display);
    syncCanvas = link;
    updateView();
}
void LineTimetableWidget::sync() {
    if (!syncCanvas || !display)
        return;
    auto data = *display;
    std::unordered_set<core::TrainID> ids;
    data.timetableColumns.clear();
    for (int c = 0; c < m->columnCount(); ++c) {
        ids.insert(m->column(c).trainId);
        data.timetableColumns.push_back(m->column(c));
    }
    auto remove = [](auto& v, auto predicate) {
        v.erase(std::remove_if(v.begin(), v.end(), predicate), v.end());
    };
    remove(data.trainRuns, [&](auto& r) { return !ids.count(r.trainId); });
    remove(data.conflicts, [&](auto& r) { return !ids.count(r.trainA) || !ids.count(r.trainB); });
    canvas->setDisplayData(data);
}
bool LineTimetableWidget::stationAlignEnabled() const {
    return stationAlignCheck && stationAlignCheck->isChecked();
}

void LineTimetableWidget::setStationAlignEnabled(bool enabled) {
    stationAlignCheck->setChecked(enabled);
}

void LineTimetableWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (stationAlignEnabled()) syncStationAlignment();
}

void LineTimetableWidget::moveEvent(QMoveEvent* event) {
    QWidget::moveEvent(event);
    if (stationAlignEnabled()) syncStationAlignment();
}

bool LineTimetableWidget::eventFilter(QObject* watched, QEvent* event) {
    if ((event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride) &&
        (watched == this || watched == table->horizontalHeader() ||
         watched == table->horizontalHeader()->viewport()) && !isEditing()) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::Copy) || key->matches(QKeySequence::Paste))
            return QApplication::sendEvent(table, key);
    }
    if ((event->type() == QEvent::Resize || event->type() == QEvent::Move || event->type() == QEvent::Show) &&
        (watched == canvas || watched == table->viewport()) && stationAlignEnabled())
        syncStationAlignment();
    return QWidget::eventFilter(watched, event);
}

void LineTimetableWidget::syncStationAlignment() {
    if (!canvas) return;
    if (!stationAlignEnabled()) {
        lastAlignmentHint.clear();
        canvas->clearStationAlignment();
        return;
    }
    auto notify = [this](const QString& message) {
        if (lastAlignmentHint == message) return;
        lastAlignmentHint = message;
        emit hint(message, false);
    };
    auto fallback = [&](const QString& message) {
        canvas->clearStationAlignment();
        notify(message);
    };
    const auto& stations = m->stations();
    const auto& rows = canvas->displayData().stationRows;
    const int count = static_cast<int>(stations.size());
    if (!count || rows.size() != stations.size() ||
        !std::equal(stations.begin(), stations.end(), rows.begin(),
                    [](const auto& a, const auto& b) { return a.stationId == b.stationId; }))
        return fallback(QStringLiteral("当前站序不匹配，无法启用站序对齐，已保持比例纵轴"));

    struct Bounds { int top = -1, bottom = -1; };
    std::vector<Bounds> bounds(count);
    for (int r = 0; r < m->rowCount(); ++r) {
        const int i = m->row(r).station;
        if (i < 0 || i >= count || table->isRowHidden(r)) continue;
        const int pos = table->verticalHeader()->sectionPosition(r);
        auto& span = bounds[i];
        if (span.top < 0 || pos < span.top) span.top = pos;
        span.bottom = std::max(span.bottom, pos + table->rowHeight(r));
    }

    DiagramCanvasWidget::StationAlignmentState alignment;
    auto& centers = alignment.stationScreenY;
    centers.resize(count);
    int first = -1, last = -1;
    for (int i = 0; i < count; ++i) {
        if (bounds[i].top < 0) continue;
        centers[i] = 0.5 * (bounds[i].top + bounds[i].bottom);
        if (last < 0) {
            first = i;
        } else {
            if (centers[i] < centers[last] - 0.5)
                return fallback(QStringLiteral("当前表与图站序方向不一致，无法启用站序对齐"));
            const double span = stations[i].yNormalized - stations[last].yNormalized;
            for (int j = last + 1; j < i; ++j) {
                const double ratio = span < 1e-9 ? double(j - last) / (i - last)
                    : (stations[j].yNormalized - stations[last].yNormalized) / span;
                centers[j] = centers[last] + ratio * (centers[i] - centers[last]);
            }
        }
        last = i;
        ++alignment.alignedStations;
    }
    if (first < 0)
        return fallback(QStringLiteral("当前所有车站均被隐藏，无可对齐站序，已保持比例纵轴"));

    // Extend the visible scale beyond either endpoint, even when only one station remains.
    const double span = stations[last].yNormalized - stations[first].yNormalized;
    auto extend = [&](int i, int anchor) {
        const double distance = stations[i].yNormalized - stations[anchor].yNormalized;
        return centers[anchor] + (span < 1e-9 ? 26.0 * (i - anchor)
                                              : distance * (centers[last] - centers[first]) / span);
    };
    for (int i = first - 1; i >= 0; --i) centers[i] = extend(i, first);
    for (int i = last + 1; i < count; ++i) centers[i] = extend(i, last);

    auto* scroll = table->verticalScrollBar();
    alignment.active = true;
    alignment.hideStationLabels = false;
    alignment.totalStations = count;
    alignment.hiddenStations = count - alignment.alignedStations;
    alignment.scrollMin = scroll->minimum();
    alignment.scrollMax = scroll->maximum();
    alignment.scrollPage = scroll->pageStep();
    alignment.scrollValue = scroll->value();
    const double top = canvas->mapFromGlobal(table->viewport()->mapToGlobal(QPoint(0, 0))).y();
    for (auto& center : centers) center += top - alignment.scrollValue;
    alignment.statusHint = alignment.hiddenStations
        ? QStringLiteral("站序对齐已开启：已对齐 %1/%2 站（%3 个隐藏站按比例插值）")
              .arg(alignment.alignedStations).arg(count).arg(alignment.hiddenStations)
        : QStringLiteral("站序对齐已开启：已对齐 %1/%1 站").arg(count);
    canvas->setStationAlignment(alignment);
    notify(alignment.statusHint);
}

bool LineTimetableWidget::syncWithDiagramEnabled() const {
    return syncSelection->isChecked();
}

void LineTimetableWidget::setSyncWithDiagramEnabled(bool enabled) {
    syncSelection->setChecked(enabled);
}

bool LineTimetableWidget::scrollToTrain(const core::TrainID& trainId) {
    return scrollToCell(trainId);
}

bool LineTimetableWidget::scrollToCell(const core::TrainID& trainId, const core::OccurrenceID& occurrenceId,
                                       const core::StationID& stationId, int preferredField) {
    if (isEditing()) return false;
    for (int c = 0; c < m->columnCount(); ++c) {
        if (m->column(c).trainId != trainId) continue;
        int r = table->currentIndex().row();
        const auto occ = QString::fromStdString(occurrenceId);
        const auto station = QString::fromStdString(stationId);
        int best = 4;
        for (int i = 0; i < m->rowCount() && best && (!occ.isEmpty() || !station.isEmpty()); ++i) {
            if (table->isRowHidden(i) || m->row(i).station < 0) continue;
            const auto idx = m->index(i, c);
            const auto field = m->row(i).field;
            const bool matches = !preferredField || field == M::CombinedStop ||
                (preferredField == 1 && field == M::Arrival) ||
                (preferredField == 2 && field == M::Departure);
            int rank;
            if (!occ.isEmpty() && idx.data(M::Occurrence).toString() == occ) rank = 0;
            else if (!station.isEmpty() && idx.data(M::StationId).toString() == station) rank = 2;
            else continue;
            if (!matches) ++rank;
            if (rank < best) {
                best = rank;
                r = i;
            }
        }
        if (r < 0 || m->row(r).station < 0 || table->isRowHidden(r)) {
            for (r = 0; r < m->rowCount(); ++r)
                if (!table->isRowHidden(r) && m->row(r).station >= 0 &&
                    !m->index(r, c).data(M::Occurrence).toString().isEmpty()) break;
            if (r == m->rowCount()) r = 0;
        }
        const auto index = m->index(r, c);
        if (!index.isValid()) return false;
        QScopedValueRollback<bool> guard(restoring, true);
        table->setCurrentIndex(index);
        table->scrollTo(index, QAbstractItemView::PositionAtCenter);
        return true;
    }
    return false;
}

bool LineTimetableWidget::isEditing() const {
    return table->findChild<QLineEdit*>("axisTimeEditor") != nullptr;
}
void LineTimetableWidget::setMaximized(bool b) {
    if (maximized == b)
        return;
    maximized = b;
    updateView();
}
void LineTimetableWidget::capture() {
    auto x = table->currentIndex();
    if (!x.isValid())
        return;
    auto rect = table->visualRect(x);
    anchor = {x.data(M::TrainId).toString(),
              x.data(M::Occurrence).toString(),
              x.data(M::StationId).toString(),
              x.row(),
              x.column(),
              x.data(M::FieldType).toInt(),
              rect.x(),
              rect.y()};
}
void LineTimetableWidget::restore() {
    QScopedValueRollback<bool> guard(restoring, true);
    if (anchor.row < 0)
        return;
    if (!m->columnCount() || !m->rowCount()) {
        emit hint("筛选或数据变化后没有可显示的车次", false);
        return;
    }
    int col = -1;
    for (int c = 0; c < m->columnCount(); ++c)
        if (m->headerData(c, Qt::Horizontal, M::TrainId) == anchor.train) {
            col = c;
            break;
        }
    bool lost = col < 0;
    if (lost)
        col = std::min(anchor.col, m->columnCount() - 1);
    int best = -1, score = -1;
    for (int r = 0; r < m->rowCount(); ++r) {
        if (table->isRowHidden(r))
            continue;
        auto x = m->index(r, col);
        bool field = x.data(M::FieldType).toInt() == anchor.field;
        bool occ = !lost && !anchor.occ.isEmpty() && x.data(M::Occurrence) == anchor.occ;
        bool station = x.data(M::StationId).toString() == anchor.station;
        int rank = (occ ? 4 : station ? 2 : 0) + int(field);
        if (rank < 2 && !anchor.station.isEmpty())
            rank = 0;
        if (rank > score || (rank == score && std::abs(r - anchor.row) < std::abs(best - anchor.row))) {
            best = r;
            score = rank;
        }
    }
    if (best < 0)
        return;
    auto x = m->index(best, col);
    table->setCurrentIndex(x);
    table->horizontalScrollBar()->setValue(table->horizontalHeader()->sectionPosition(col) - anchor.x);
    table->verticalScrollBar()->setValue(table->verticalHeader()->sectionPosition(best) - anchor.y);
    if (lost || score < 2 || (!anchor.occ.isEmpty() && score < 4))
        emit hint("原车次或停站已隐藏、被筛选或移除，已定位至最近可用单元格", false);
}
void LineTimetableWidget::refresh(const core::ProjectDocument& doc, const logic::DiagramAxis& axis,
                                  const logic::DiagramDisplayData& data, bool show, bool showDepots) {
    display = &data;
    state.signalsVisible = show;
    state.depotsVisible = showDepots;
    updateWindow();
    if (auto edit = table->findChild<QLineEdit*>("axisTimeEditor"))
        edit->close();
    capture();
    m->setSource(doc, axis, data, state);
    updateView(false, true);
}
void LineTimetableWidget::updateView(bool save, bool sourceChanged) {
    if (auto edit = table->findChild<QLineEdit*>("axisTimeEditor"))
        edit->close();
    state.density = state.prefs.normal;
    QSignalBlocker blocker(density);
    density->setCurrentIndex(state.density);
    if (!sourceChanged) {
        capture();
        m->apply(state);
    }
    constexpr int widths[] = {58, 74, 96}, heights[] = {22, 26, 30};
    table->horizontalHeader()->setDefaultSectionSize(widths[state.density] + trackStripWidth());
    table->verticalHeader()->setDefaultSectionSize(heights[state.density]);
    for (int r = 0; r < m->rowCount(); ++r) {
        table->setRowHeight(r, heights[state.density] - (m->isMetadataRow(r) ? 3 : 0));
        table->setRowHidden(r,
                            (!state.signalsVisible && m->headerData(r, Qt::Vertical, M::SignalBox).toBool()) ||
                            (!state.depotsVisible && m->headerData(r, Qt::Vertical, M::Depot).toBool()));
    }
    table->doItemsLayout();
    if (auto* hdr = dynamic_cast<TrainHeaderView*>(table->horizontalHeader())) {
        hdr->setHasValidAxis(m->stations().size() >= 2);
    }
    static_cast<Grid*>(table)->syncHorizontalScrollRange();
    table->horizontalHeader()->viewport()->update();
    table->viewport()->update();
    restore();
    sync();
    syncStationAlignment();
    if (save)
        AppSettings::instance().setLinePreferences(state.prefs);
}
} // namespace railweave::gui
