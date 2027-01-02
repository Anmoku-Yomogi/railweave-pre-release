#pragma once

#include "support/gui/NimbySaveWatcher.h"

#ifdef Q_OS_WIN
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <cassert>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <share.h>

namespace topodia::test_support {

inline void testNimbySaveWatcherRetry(const QString& sample) {
    QTemporaryDir directory;
    assert(directory.isValid());
    const auto staged = directory.filePath(QStringLiteral("staged.tmp"));
    const auto target = directory.filePath(QStringLiteral("locked.nimbyrails5"));
    assert(QFile::copy(sample, staged));

    int notifications = 0;
    QString received;
    gui::NimbySaveWatcher watcher;
    watcher.setDebounceMs(100);
    QObject::connect(&watcher, &gui::NimbySaveWatcher::saveChangedOnDisk, &watcher,
                     [&](const QString& path, const QString& fingerprint,
                         std::shared_ptr<import::NimbySaveParseResult> parsed) {
        assert(path == target && parsed && !parsed->stations.empty());
        received = fingerprint;
        ++notifications;
    });
    watcher.setTarget(target, {}, true);
    assert(QFile::rename(staged, target));
    int descriptor = -1;
    assert(_wsopen_s(&descriptor, target.toStdWString().c_str(), _O_RDONLY | _O_BINARY,
                     _SH_DENYRW, 0) == 0);
    QFile blocked(target);
    assert(!blocked.open(QIODevice::ReadOnly));

    auto processEvents = [&](int timeoutMs, bool untilNotified) {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs && (!untilNotified || notifications == 0)) {
            QCoreApplication::processEvents();
            QThread::msleep(10);
        }
    };
    processEvents(1000, false);
    assert(notifications == 0);
    assert(_close(descriptor) == 0);
    // 解锁后不改目录、不手动刷新，等待后台重新读取同一副本。
    processEvents(10000, true);
    assert(notifications == 1);
    assert(received.toStdString() == gui::nimbyFingerprint(target.toStdString()));
    processEvents(700, false);
    assert(notifications == 1);
    std::cout << "[PASS] support_watcher_retry unlocked copy notified once" << std::endl;
}

}  // namespace topodia::test_support
#endif
