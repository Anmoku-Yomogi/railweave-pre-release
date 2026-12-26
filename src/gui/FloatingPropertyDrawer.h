#pragma once

#include "core/Data.h"
#include "gui/SecondaryManagerDrawer.h"

#include <QFrame>
#include <QString>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTextEdit;

namespace railweave::gui {

class NetworkScene;
class QtSessionBridge;

/// 选中元素时在画布右侧自动拉起的悬浮二级属性面板（未选中或关闭时自动隐藏）。
class FloatingPropertyDrawer : public QFrame {
    Q_OBJECT

public:
    FloatingPropertyDrawer(QtSessionBridge* bridge, NetworkScene* scene, QWidget* parent = nullptr);

    bool isShowingSectionPicker() const;
    QListWidget* sectionCandidateList() const { return secCandidateList_; }
    QPushButton* sectionBackToPickerButton() const { return secBackToPickerBtn_; }
    QPushButton* splitAllSignalBoxButton() const { return btnSplitAllSignalBox_; }
    QPushButton* splitCheckedSignalBoxButton() const { return btnSplitCheckedSignalBox_; }
    QPushButton* editInterlockingButton() const { return stEditInterlockingBtn_; }
    QPushButton* convertStationKindButton() const { return stConvertKindBtn_; }
    QPushButton* singleSectionInsertSignalBoxButton() const {
        return secInsertSignalBoxBtn_;
    }
    QPushButton* lineExtendButton() const { return lineExtendBtn_; }
    QPushButton* lineColorButton() const { return lineColorBtn_; }
    QCheckBox* lineUseParentColorCheck() const { return lineUseParentColorCheck_; }

public slots:
    void refreshFromSceneSelection();
    void showEntity(TreeEntityKind kind, const QString& id);
    void dismiss();

signals:
    void visibilityChanged(bool visible);
    void signalBoxEditorRequested(const QString& stationId);
    void extendLineRequested(const QString& lineId);

private:
    void buildStationPage();
    void buildMultiStationPage();
    void buildSectionPage();
    void buildLinePage();
    void buildSectionNetPage();
    void buildSectionPickerPage();

    void populateStationPage(const core::StationID& id);
    void populateMultiStationPage(const std::vector<core::StationID>& ids);
    void populateSectionPage(const core::SectionID& id);
    void populateLinePage(const core::LineID& id);
    void chooseLineSection(int row, const QPoint& globalPos);
    void populateSectionNetPage(const core::SectionNetID& id);
    void populateSectionPickerPage(const core::SectionID& clickedSectionId);
    void openWithTitle(const QString& title, int pageIndex);

    QtSessionBridge* bridge_ = nullptr;
    NetworkScene* scene_ = nullptr;
    QLabel* headerTitle_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    bool populating_ = false;
    bool showingNonCanvasEntity_ = false;
    core::SectionID lastSceneSectionId_;
    core::StationID pickerAnchorA_;
    core::StationID pickerAnchorB_;
    bool sectionDetailUnlocked_ = false;

    // 站间候选区间选择器（page 5）
    QLabel* secPickerHintLabel_ = nullptr;
    QListWidget* secCandidateList_ = nullptr;
    QPushButton* secPickerOpenBtn_ = nullptr;
    QPushButton* secPickerSelectAllBtn_ = nullptr;
    QPushButton* secPickerSelectNoneBtn_ = nullptr;
    QPushButton* btnSplitAllSignalBox_ = nullptr;
    QPushButton* btnSplitCheckedSignalBox_ = nullptr;
    bool checkStateJustToggled_ = false;

    // 单车站表单
    core::StationID currentStationId_;
    QLabel* stKindBadgeLabel_ = nullptr;
    QLabel* stInterlockingLabel_ = nullptr;
    QPushButton* stEditInterlockingBtn_ = nullptr;
    QPushButton* stDepotConversionBtn_ = nullptr;
    QPushButton* stConvertKindBtn_ = nullptr;
    QLineEdit* stNameEdit_ = nullptr;
    QLineEdit* stShortEdit_ = nullptr;
    QComboBox* stLevelCombo_ = nullptr;
    QTextEdit* stNotesEdit_ = nullptr;
    QDoubleSpinBox* stPosX_ = nullptr;
    QDoubleSpinBox* stPosY_ = nullptr;
    QDoubleSpinBox* stLabelDx_ = nullptr;
    QDoubleSpinBox* stLabelDy_ = nullptr;
    QCheckBox* stLockedCheck_ = nullptr;

    // 多选车站批量表单
    std::vector<core::StationID> multiStationIds_;
    QLabel* multiStCountLabel_ = nullptr;
    QComboBox* multiStLevelCombo_ = nullptr;

    // 区间表单
    core::SectionID currentSectionId_;
    QPushButton* secBackToPickerBtn_ = nullptr;
    QLabel* secEndpointsLabel_ = nullptr;
    QLineEdit* secNameEdit_ = nullptr;
    QComboBox* secDirCombo_ = nullptr;
    QLineEdit* secRunTimeEdit_ = nullptr;
    QLineEdit* secHeadwayEdit_ = nullptr;
    QComboBox* secNetCombo_ = nullptr;
    QDoubleSpinBox* secOffsetSpin_ = nullptr;
    QPushButton* secColorBtn_ = nullptr;
    QLabel* secCurveInfoLabel_ = nullptr;
    QPushButton* secInsertSignalBoxBtn_ = nullptr;

    // 逻辑线路表单
    core::LineID currentLineId_;
    QLineEdit* lineNameEdit_ = nullptr;
    QComboBox* lineParentCombo_ = nullptr;
    QPushButton* lineColorBtn_ = nullptr;
    QCheckBox* lineUseParentColorCheck_ = nullptr;
    QPushButton* lineExtendBtn_ = nullptr;
    QDoubleSpinBox* lineWidthSpin_ = nullptr;
    QCheckBox* lineVisibleCheck_ = nullptr;
    QCheckBox* lineIncludeReverseCheck_ = nullptr;
    QListWidget* lineStationsList_ = nullptr;

    // SectionNet 表单
    core::SectionNetID currentNetId_;
    QLineEdit* netNameEdit_ = nullptr;
    QCheckBox* netDoubleCheck_ = nullptr;
    QLabel* netCountLabel_ = nullptr;
};

}  // namespace railweave::gui
