#pragma once

#include "logic/StationYardTemplates.h"
#include <QDialog>

class QLabel;
class QListWidget;
class QTableWidget;

namespace railweave::gui {

std::vector<logic::StationYardTemplate> loadCustomStationYardTemplates();
bool saveCustomStationYardTemplates(const std::vector<logic::StationYardTemplate>& templates,
                                    QString* errorOut = nullptr);
bool upsertCustomStationYardTemplate(const logic::StationYardTemplate& tpl, QString* errorOut = nullptr);

class SaveCustomYardTemplateDialog final : public QDialog {
    Q_OBJECT
public:
    explicit SaveCustomYardTemplateDialog(const core::Station& station, QWidget* parent = nullptr);
};

class ManageCustomYardTemplatesDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ManageCustomYardTemplatesDialog(QWidget* parent = nullptr);

private:
    void refreshList(int row);
    void preview(int row);
    void editSelected();
    void deleteSelected();
    void importJson();
    void exportJson();
    void saveChanges(std::vector<logic::StationYardTemplate> next, int row);

    std::vector<logic::StationYardTemplate> templates_;
    QListWidget* list_;
    QLabel* details_;
    QTableWidget* tracks_;
    QLabel* platforms_;
    QPushButton* edit_;
    QPushButton* remove_;
    QPushButton* export_;
};

}  // namespace railweave::gui
