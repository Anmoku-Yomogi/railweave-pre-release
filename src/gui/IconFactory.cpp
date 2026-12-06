#include "gui/IconFactory.h"

#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPolygonF>

namespace railweave::gui {

namespace {

void drawIconShape(QPainter& p, IconId id, const QColor& fg) {
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(fg, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (id) {
        case IconId::Select: {
            QPolygonF arrow;
            arrow << QPointF(6, 4) << QPointF(6, 18) << QPointF(10, 14.5)
                  << QPointF(13.5, 20) << QPointF(15.5, 19) << QPointF(12, 13.5)
                  << QPointF(17, 13.5);
            p.setBrush(fg);
            p.setPen(QPen(fg, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolygon(arrow);
            break;
        }
        case IconId::SlideAlongSection: {
            // 沿区间斜线滑动车站示意图
            p.setPen(QPen(fg, 1.6, Qt::DashLine, Qt::RoundCap));
            p.drawLine(3.5, 20.5, 20.5, 3.5);
            p.setPen(QPen(fg, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            // 左下/右上双向沿线箭头
            p.drawLine(7.5, 16.5, 4.5, 19.5);
            p.drawLine(4.5, 16.5, 4.5, 19.5);
            p.drawLine(4.5, 19.5, 7.5, 19.5);
            p.drawLine(16.5, 7.5, 19.5, 4.5);
            p.drawLine(16.5, 4.5, 19.5, 4.5);
            p.drawLine(19.5, 4.5, 19.5, 7.5);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(12, 12), 3.2, 3.2);
            break;
        }
        case IconId::Pan: {
            p.drawLine(12, 4, 12, 20);
            p.drawLine(4, 12, 20, 12);
            p.drawLine(9.5, 6.5, 12, 4);
            p.drawLine(14.5, 6.5, 12, 4);
            p.drawLine(9.5, 17.5, 12, 20);
            p.drawLine(14.5, 17.5, 12, 20);
            p.drawLine(6.5, 9.5, 4, 12);
            p.drawLine(6.5, 14.5, 4, 12);
            p.drawLine(17.5, 9.5, 20, 12);
            p.drawLine(17.5, 14.5, 20, 12);
            break;
        }
        case IconId::AddStation: {
            p.setPen(QPen(fg, 2.2));
            p.drawEllipse(QPointF(11, 12), 5.5, 5.5);
            p.drawLine(17, 5, 21, 5);
            p.drawLine(19, 3, 19, 7);
            break;
        }
        case IconId::BranchStation: {
            p.setBrush(fg);
            p.drawEllipse(QPointF(6.5, 17.5), 2.5, 2.5);
            p.drawLine(QPointF(8.5, 15.5), QPointF(14.5, 9.5));
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(16.5, 7.5), 3.0, 3.0);
            p.setPen(QPen(fg, 1.5, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(16.5, 15.0), QPointF(16.5, 20.0));
            p.drawLine(QPointF(14.0, 17.5), QPointF(19.0, 17.5));
            break;
        }
        case IconId::BranchStationChain: {
            p.drawLine(QPointF(5.5, 18.0), QPointF(11.5, 12.0));
            p.drawLine(QPointF(11.5, 12.0), QPointF(17.5, 6.0));
            p.setBrush(fg);
            p.drawEllipse(QPointF(5.5, 18.0), 2.1, 2.1);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(11.5, 12.0), 2.3, 2.3);
            p.drawEllipse(QPointF(17.5, 6.0), 2.5, 2.5);
            p.setPen(QPen(fg, 1.5, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(16.5, 15.5), QPointF(16.5, 20.0));
            p.drawLine(QPointF(14.3, 17.75), QPointF(18.7, 17.75));
            break;
        }
        case IconId::AddSignalBox: {
            p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            QPolygonF diamond;
            diamond << QPointF(10.5, 5.5) << QPointF(16.5, 12.0)
                    << QPointF(10.5, 18.5) << QPointF(4.5, 12.0);
            p.drawPolygon(diamond);
            p.drawLine(17, 5, 21, 5);
            p.drawLine(19, 3, 19, 7);
            break;
        }
        case IconId::AddSection: {
            p.drawLine(6.5, 17.5, 17.5, 6.5);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(5.5, 18.5), 2.5, 2.5);
            p.drawEllipse(QPointF(18.5, 5.5), 2.5, 2.5);
            break;
        }
        case IconId::QuickSection: {
            p.setPen(QPen(fg, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(5.0, 15.5, 15.5, 5.0);
            p.drawLine(8.5, 19.0, 19.0, 8.5);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(5.0, 17.2), 2.2, 2.2);
            p.drawEllipse(QPointF(17.2, 6.8), 2.2, 2.2);
            QPolygonF bolt;
            bolt << QPointF(18.5, 13.0) << QPointF(15.5, 17.5) << QPointF(18.0, 17.5)
                 << QPointF(16.5, 21.5) << QPointF(21.0, 16.5) << QPointF(18.4, 16.5);
            p.setBrush(fg);
            p.setPen(Qt::NoPen);
            p.drawPolygon(bolt);
            break;
        }
        case IconId::BuildLine: {
            QPainterPath path;
            path.moveTo(4, 17);
            path.lineTo(10, 11);
            path.lineTo(14, 14);
            path.lineTo(20, 6);
            p.setPen(QPen(fg, 2.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(path);
            p.setBrush(fg);
            p.drawEllipse(QPointF(4, 17), 1.8, 1.8);
            p.drawEllipse(QPointF(10, 11), 1.8, 1.8);
            p.drawEllipse(QPointF(14, 14), 1.8, 1.8);
            p.drawEllipse(QPointF(20, 6), 1.8, 1.8);
            break;
        }
        case IconId::SplitSection: {
            p.drawLine(3, 12, 8.5, 12);
            p.drawLine(15.5, 12, 21, 12);
            p.setPen(QPen(fg, 2.0));
            p.drawEllipse(QPointF(12, 12), 3.3, 3.3);
            p.drawLine(12, 4, 12, 7.5);
            break;
        }
        case IconId::PickRoute: {
            QPainterPath routePath;
            routePath.moveTo(5, 18);
            routePath.cubicTo(6, 8, 17, 16, 18, 6);
            p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(routePath);
            p.setBrush(Qt::white);
            p.setPen(QPen(fg, 1.8));
            p.drawEllipse(QPointF(5, 18), 2.5, 2.5);
            p.drawEllipse(QPointF(12, 12), 2.2, 2.2);
            p.drawEllipse(QPointF(18, 6), 2.5, 2.5);
            break;
        }
        case IconId::CurveCycle: {
            QPainterPath path;
            path.moveTo(4, 17);
            path.quadTo(12, 3, 20, 17);
            p.drawPath(path);
            p.setBrush(fg);
            p.drawEllipse(QPointF(12, 9.5), 1.8, 1.8);
            break;
        }
        case IconId::Rename: {
            QPainterPath penPath;
            penPath.moveTo(5.0, 19.0);
            penPath.lineTo(6.5, 13.5);
            penPath.lineTo(15.5, 4.5);
            penPath.lineTo(19.5, 8.5);
            penPath.lineTo(10.5, 17.5);
            penPath.closeSubpath();
            p.drawPath(penPath);
            p.drawLine(QPointF(13.5, 6.5), QPointF(17.5, 10.5));
            break;
        }
        case IconId::Lock: {
            p.drawRoundedRect(QRectF(6.0, 10.5, 12.0, 9.0), 2.0, 2.0);
            QPainterPath shackle;
            shackle.moveTo(8.5, 10.5);
            shackle.lineTo(8.5, 8.0);
            shackle.arcTo(QRectF(8.5, 4.5, 7.0, 7.0), 180, -180);
            shackle.lineTo(15.5, 10.5);
            p.drawPath(shackle);
            p.drawLine(QPointF(12.0, 13.5), QPointF(12.0, 16.5));
            break;
        }
        case IconId::Unlock: {
            p.drawRoundedRect(QRectF(6.0, 11.0, 12.0, 8.5), 2.0, 2.0);
            QPainterPath shackle;
            shackle.moveTo(8.5, 11.0);
            shackle.lineTo(8.5, 8.0);
            shackle.arcTo(QRectF(8.5, 4.5, 7.0, 7.0), 180, -160);
            p.drawPath(shackle);
            p.drawLine(QPointF(12.0, 14.0), QPointF(12.0, 16.8));
            break;
        }
        case IconId::KeyAnchor: {
            p.drawEllipse(QPointF(12.0, 12.0), 5.5, 5.5);
            p.setBrush(fg);
            p.drawEllipse(QPointF(12.0, 12.0), 2.0, 2.0);
            p.setBrush(Qt::NoBrush);
            p.drawLine(12, 3, 12, 6);
            p.drawLine(12, 18, 12, 21);
            p.drawLine(3, 12, 6, 12);
            p.drawLine(18, 12, 21, 12);
            break;
        }
        case IconId::Delete: {
            p.drawLine(5, 7, 19, 7);
            p.drawLine(9.5, 7, 9.5, 4.5);
            p.drawLine(9.5, 4.5, 14.5, 4.5);
            p.drawLine(14.5, 4.5, 14.5, 7);
            p.drawRoundedRect(QRectF(7.0, 7.0, 10.0, 13.0), 1.6, 1.6);
            p.drawLine(10.0, 10.5, 10.0, 17.0);
            p.drawLine(14.0, 10.5, 14.0, 17.0);
            break;
        }
        case IconId::Undo: {
            QPainterPath arc;
            arc.moveTo(7, 9);
            arc.lineTo(14.5, 9);
            arc.cubicTo(19, 9, 19, 17, 14.5, 17);
            arc.lineTo(9, 17);
            p.drawPath(arc);
            p.drawLine(9.5, 6, 6.5, 9);
            p.drawLine(9.5, 12, 6.5, 9);
            break;
        }
        case IconId::Redo: {
            QPainterPath arc;
            arc.moveTo(17, 9);
            arc.lineTo(9.5, 9);
            arc.cubicTo(5, 9, 5, 17, 9.5, 17);
            arc.lineTo(15, 17);
            p.drawPath(arc);
            p.drawLine(14.5, 6, 17.5, 9);
            p.drawLine(14.5, 12, 17.5, 9);
            break;
        }
        case IconId::AlignLeft: {
            p.drawLine(4, 4, 4, 20);
            p.setBrush(fg);
            p.drawRoundedRect(QRectF(7, 6.5, 11, 3.5), 1, 1);
            p.drawRoundedRect(QRectF(7, 13.5, 7, 3.5), 1, 1);
            break;
        }
        case IconId::AlignRight: {
            p.drawLine(20, 4, 20, 20);
            p.setBrush(fg);
            p.drawRoundedRect(QRectF(6, 6.5, 11, 3.5), 1, 1);
            p.drawRoundedRect(QRectF(10, 13.5, 7, 3.5), 1, 1);
            break;
        }
        case IconId::AlignTop: {
            p.drawLine(4, 4, 20, 4);
            p.setBrush(fg);
            p.drawRoundedRect(QRectF(6.5, 7, 3.5, 11), 1, 1);
            p.drawRoundedRect(QRectF(13.5, 7, 3.5, 7), 1, 1);
            break;
        }
        case IconId::AlignBottom: {
            p.drawLine(4, 20, 20, 20);
            p.setBrush(fg);
            p.drawRoundedRect(QRectF(6.5, 6, 3.5, 11), 1, 1);
            p.drawRoundedRect(QRectF(13.5, 10, 3.5, 7), 1, 1);
            break;
        }
        case IconId::AlignCenterH: {
            p.drawLine(3, 12, 21, 12);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(7, 12), 2.3, 2.3);
            p.drawEllipse(QPointF(17, 12), 2.3, 2.3);
            break;
        }
        case IconId::AlignCenterV: {
            p.drawLine(12, 3, 12, 21);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(12, 7), 2.3, 2.3);
            p.drawEllipse(QPointF(12, 17), 2.3, 2.3);
            break;
        }
        case IconId::DistributeH: {
            p.drawLine(4, 5, 4, 19);
            p.drawLine(12, 5, 12, 19);
            p.drawLine(20, 5, 20, 19);
            p.setBrush(fg);
            p.drawEllipse(QPointF(4, 12), 1.8, 1.8);
            p.drawEllipse(QPointF(12, 12), 1.8, 1.8);
            p.drawEllipse(QPointF(20, 12), 1.8, 1.8);
            break;
        }
        case IconId::DistributeV: {
            p.drawLine(5, 4, 19, 4);
            p.drawLine(5, 12, 19, 12);
            p.drawLine(5, 20, 19, 20);
            p.setBrush(fg);
            p.drawEllipse(QPointF(12, 4), 1.8, 1.8);
            p.drawEllipse(QPointF(12, 12), 1.8, 1.8);
            p.drawEllipse(QPointF(12, 20), 1.8, 1.8);
            break;
        }
        case IconId::Straighten: {
            p.drawLine(4, 17, 20, 7);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(4.5, 16.5), 2.2, 2.2);
            p.drawEllipse(QPointF(12, 12), 2.2, 2.2);
            p.drawEllipse(QPointF(19.5, 7.5), 2.2, 2.2);
            break;
        }
        case IconId::Octilinear45: {
            QPainterPath path;
            path.moveTo(4, 18);
            path.lineTo(10, 18);
            path.lineTo(15, 13);
            path.lineTo(15, 6);
            path.lineTo(20, 6);
            p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(path);
            break;
        }
        case IconId::SnapGrid: {
            QPen gp(fg, 1.3);
            p.setPen(gp);
            p.drawLine(8, 4, 8, 20);
            p.drawLine(16, 4, 16, 20);
            p.drawLine(4, 8, 20, 8);
            p.drawLine(4, 16, 20, 16);
            p.setBrush(fg);
            p.drawEllipse(QPointF(8, 8), 2.0, 2.0);
            p.drawEllipse(QPointF(16, 16), 2.0, 2.0);
            break;
        }
        case IconId::ParallelOffset: {
            p.drawLine(4, 9, 20, 9);
            p.drawLine(4, 15, 20, 15);
            p.drawLine(17, 6.5, 20, 9);
            p.drawLine(7, 17.5, 4, 15);
            break;
        }
        case IconId::ResetStraight: {
            QPen dashed(fg, 1.3, Qt::DashLine);
            p.setPen(dashed);
            QPainterPath curve;
            curve.moveTo(4, 16);
            curve.quadTo(12, 5, 20, 16);
            p.drawPath(curve);
            p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(4, 16, 20, 16);
            break;
        }
        case IconId::AutoLayoutLabels: {
            p.setPen(QPen(fg, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(4, 5, 10, 5), 1.5, 1.5);
            p.drawRoundedRect(QRectF(10, 14, 10, 5), 1.5, 1.5);
            p.setBrush(fg);
            p.drawEllipse(QPointF(6.5, 16.5), 1.6, 1.6);
            p.drawEllipse(QPointF(17.5, 7.5), 1.6, 1.6);
            break;
        }
        case IconId::DrawerStations: {
            p.drawEllipse(QPointF(8, 8), 3, 3);
            p.drawLine(13, 8, 20, 8);
            p.drawEllipse(QPointF(8, 16), 3, 3);
            p.drawLine(13, 16, 20, 16);
            break;
        }
        case IconId::DrawerSections: {
            p.drawLine(5, 8, 19, 8);
            p.drawLine(5, 16, 19, 16);
            p.drawLine(15, 5.5, 18.5, 8);
            p.drawLine(9, 18.5, 5.5, 16);
            break;
        }
        case IconId::DrawerLines: {
            p.setPen(QPen(fg, 2.2, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(4, 7, 20, 7);
            p.drawLine(4, 12, 20, 12);
            p.drawLine(4, 17, 14, 17);
            break;
        }
        case IconId::DrawerSectionNets: {
            p.drawRoundedRect(QRectF(4, 4, 7, 7), 1.5, 1.5);
            p.drawRoundedRect(QRectF(13, 4, 7, 7), 1.5, 1.5);
            p.drawRoundedRect(QRectF(8.5, 13, 7, 7), 1.5, 1.5);
            break;
        }
        case IconId::DrawerLayouts: {
            p.drawRoundedRect(QRectF(4, 5, 13, 10), 1.5, 1.5);
            p.drawLine(8, 18, 20, 18);
            p.drawLine(20, 9, 20, 18);
            break;
        }
        case IconId::DrawerValidation: {
            p.drawEllipse(QPointF(12, 12), 8, 8);
            p.drawLine(8.5, 12.5, 11, 15);
            p.drawLine(11, 15, 16, 9.5);
            break;
        }
        case IconId::DrawerHistory: {
            p.drawArc(QRectF(5, 5, 14, 14), 45 * 16, 275 * 16);
            p.drawLine(12, 8, 12, 12.5);
            p.drawLine(12, 12.5, 15, 14);
            break;
        }
        case IconId::DrawerRoutes: {
            QPainterPath rp;
            rp.moveTo(5, 17);
            rp.lineTo(10, 17);
            rp.quadTo(12, 17, 13, 12);
            rp.quadTo(14, 7, 19, 7);
            p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPath(rp);
            p.setBrush(fg);
            p.drawEllipse(QPointF(5, 17), 2.2, 2.2);
            p.drawEllipse(QPointF(19, 7), 2.2, 2.2);
            break;
        }
        case IconId::DrawerTrainTypes: {
            p.drawRoundedRect(QRectF(4, 5, 11, 5.5), 1.5, 1.5);
            p.drawRoundedRect(QRectF(8, 13.5, 12, 5.5), 1.5, 1.5);
            p.drawLine(9, 10.5, 9, 16);
            p.drawLine(9, 16, 8, 16);
            break;
        }
        case IconId::DrawerTrains: {
            p.drawRoundedRect(QRectF(6, 4, 12, 13), 3.0, 3.0);
            p.drawLine(8, 9.5, 16, 9.5);
            p.setBrush(fg);
            p.drawEllipse(QPointF(9, 13.5), 1.1, 1.1);
            p.drawEllipse(QPointF(15, 13.5), 1.1, 1.1);
            p.drawLine(8.5, 17, 6.5, 20);
            p.drawLine(15.5, 17, 17.5, 20);
            break;
        }
        case IconId::DrawerStationTimetable: {
            p.drawRoundedRect(QRectF(4, 5, 16, 14), 1.8, 1.8);
            p.drawLine(4, 9.5, 20, 9.5);
            p.drawLine(9.5, 9.5, 9.5, 19);
            p.drawLine(12, 13, 17, 13);
            p.drawLine(12, 16, 17, 16);
            break;
        }
        case IconId::FileNew: {
            QPainterPath doc;
            doc.moveTo(6, 4);
            doc.lineTo(14, 4);
            doc.lineTo(18, 8);
            doc.lineTo(18, 20);
            doc.lineTo(6, 20);
            doc.closeSubpath();
            p.drawPath(doc);
            p.drawLine(12, 10, 12, 16);
            p.drawLine(9, 13, 15, 13);
            break;
        }
        case IconId::FileOpen: {
            QPainterPath f;
            f.moveTo(4, 7);
            f.lineTo(9, 7);
            f.lineTo(11, 9);
            f.lineTo(20, 9);
            f.lineTo(20, 18);
            f.lineTo(4, 18);
            f.closeSubpath();
            p.drawPath(f);
            break;
        }
        case IconId::FileSave: {
            p.drawRoundedRect(QRectF(5, 4, 14, 16), 1.5, 1.5);
            p.drawRect(QRectF(8, 4, 7, 5));
            p.drawRect(QRectF(8, 13, 8, 7));
            break;
        }
        case IconId::ExportPng: {
            p.drawRoundedRect(QRectF(4, 5, 16, 14), 1.5, 1.5);
            p.drawLine(6, 16, 10, 11.5);
            p.drawLine(10, 11.5, 13.5, 14.5);
            p.drawLine(13.5, 14.5, 16, 12);
            p.drawLine(16, 12, 18.5, 16);
            break;
        }
        case IconId::ZoomIn: {
            p.drawEllipse(QPointF(10.5, 10.5), 5.5, 5.5);
            p.drawLine(15, 15, 19.5, 19.5);
            p.drawLine(8, 10.5, 13, 10.5);
            p.drawLine(10.5, 8, 10.5, 13);
            break;
        }
        case IconId::ZoomOut: {
            p.drawEllipse(QPointF(10.5, 10.5), 5.5, 5.5);
            p.drawLine(15, 15, 19.5, 19.5);
            p.drawLine(8, 10.5, 13, 10.5);
            break;
        }
        case IconId::ZoomFit: {
            p.drawLine(4, 8, 4, 4);
            p.drawLine(4, 4, 8, 4);
            p.drawLine(16, 4, 20, 4);
            p.drawLine(20, 4, 20, 8);
            p.drawLine(4, 16, 4, 20);
            p.drawLine(4, 20, 8, 20);
            p.drawLine(16, 20, 20, 20);
            p.drawLine(20, 20, 20, 16);
            p.drawRect(QRectF(8.5, 8.5, 7, 7));
            break;
        }
        case IconId::Filter: {
            QPainterPath funnel;
            funnel.moveTo(4.0, 5.5);
            funnel.lineTo(20.0, 5.5);
            funnel.lineTo(13.8, 12.2);
            funnel.lineTo(13.8, 18.8);
            funnel.lineTo(10.2, 17.2);
            funnel.lineTo(10.2, 12.2);
            funnel.closeSubpath();
            p.setPen(QPen(fg, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(funnel);
            break;
        }
        case IconId::WorkspaceNetwork: {
            p.drawLine(5, 17, 11, 8);
            p.drawLine(11, 8, 19, 13);
            p.setBrush(Qt::white);
            p.drawEllipse(QPointF(5, 17), 2.3, 2.3);
            p.drawEllipse(QPointF(11, 8), 2.3, 2.3);
            p.drawEllipse(QPointF(19, 13), 2.3, 2.3);
            break;
        }
        case IconId::WorkspaceScheduling: {
            p.drawRoundedRect(QRectF(4, 4, 16, 16), 2.0, 2.0);
            p.drawLine(4, 9.5, 20, 9.5);
            p.drawLine(4, 14.5, 20, 14.5);
            p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(7, 6.5, 17, 17.5);
            p.drawLine(17, 6.5, 7, 17.5);
            break;
        }
    }
}

QPixmap renderPixmap(IconId id, const QColor& fg) {
    QPixmap pm(48, 48);
    pm.setDevicePixelRatio(2.0);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    drawIconShape(p, id, fg);
    return pm;
}

}  // namespace

QIcon IconFactory::make(IconId id, const QColor& normalColor, const QColor& onColor) {
    QIcon icon;
    icon.addPixmap(renderPixmap(id, normalColor), QIcon::Normal, QIcon::Off);
    icon.addPixmap(renderPixmap(id, onColor), QIcon::Normal, QIcon::On);
    icon.addPixmap(renderPixmap(id, QColor("#CBD5E1")), QIcon::Disabled, QIcon::Off);
    return icon;
}

}  // namespace railweave::gui
