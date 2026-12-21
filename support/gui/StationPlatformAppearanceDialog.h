#pragma once

#include "core/Data.h"
#include <QDialog>

class QListWidget;
class QComboBox;
class QLineEdit;

namespace railweave::gui {

class StationPlatformAppearanceDialog final : public QDialog {
    Q_OBJECT
public:
    StationPlatformAppearanceDialog(const core::Station& station,
                                    std::vector<core::StationPlatformAppearance> values,
                                    QWidget* parent = nullptr);
    const auto& appearances() const { return values_; }
    bool addPlatform(core::StationPlatformAppearance value);
    bool editPlatform(const core::StationPlatformID& id, core::StationPlatformAppearance value);
    bool removePlatform(core::StationPlatformID id);
    bool movePlatform(int offset);
    void accept() override;

private:
    void refresh(int row);
    void loadRow(int row);
    void loadTracks();
    void saveRow();
    bool valid(const core::StationPlatformAppearance& value) const;
    core::StationYardLayout yard_;
    std::vector<core::StationPlatformAppearance> values_;
    QListWidget *groups_, *tracks_;
    QLineEdit* name_;
    QComboBox *layer_, *kind_;
    bool loading_ = false;
};

}  // namespace railweave::gui
