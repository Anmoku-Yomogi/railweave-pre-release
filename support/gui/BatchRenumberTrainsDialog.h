#pragma once

#include "app/TrainCommands.h"
#include <QDialog>

class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace railweave::gui {

class QtSessionBridge;

class BatchRenumberTrainsDialog : public QDialog {
    Q_OBJECT
public:
    explicit BatchRenumberTrainsDialog(QtSessionBridge* bridge, QWidget* parent = nullptr,
                                       const core::NumberRangeID& initialRange = {});
private:
    void reloadRanges(const core::NumberRangeID& preferred);
    void refresh();
    void submit();

    QtSessionBridge* bridge_;
    QComboBox *line_, *type_, *direction_, *range_, *parity_;
    QSpinBox* step_;
    QTableWidget* table_;
    QLabel* summary_;
    QPushButton* apply_;
    app::BatchRenumberFilter filter_;
    app::BatchRenumberPlan plan_;
};

}  // namespace railweave::gui
