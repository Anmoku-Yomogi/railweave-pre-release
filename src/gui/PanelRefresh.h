#pragma once

#include <QEvent>
#include <QWidget>
#include <functional>
#include <utility>

namespace topodia::gui {

enum class PanelMode { Standalone, Managed };

// 仅宿主明确托管的页面延迟刷新。首次显示或程序主动读取时同步兑现，
// 回调前清除标记，允许刷新期间的选择恢复、信号处理再次读取页面。
class PanelRefresh final : public QObject {
public:
    PanelRefresh(QWidget* page, PanelMode mode, std::function<void()> refresh)
        : page_(page), managed_(mode == PanelMode::Managed), refresh_(std::move(refresh)) {
        if (managed_) page_->installEventFilter(this);
    }

    bool deferred() const { return managed_ && !page_->isVisible(); }
    bool pending() const { return pending_; }
    void markClean() { pending_ = false; }
    void request() {
        pending_ = true;
        if (!deferred()) ensure();
    }
    void ensure() const {
        if (std::exchange(pending_, false)) refresh_();
    }

private:
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Show) ensure();
        return false;
    }

    QWidget* page_;
    bool managed_;
    std::function<void()> refresh_;
    mutable bool pending_ = false;
};

}  // namespace topodia::gui
