#include "asio_driver_lease.hpp"
#include <QCoreApplication>
#include <QProcess>
#include <QUuid>
#include <iostream>
#include <memory>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto arguments = app.arguments();
    if (arguments.size() == 3) {
        try { jam2::audio::AsioDriverLease lease(arguments[2].toStdString()); return 0; }
        catch (const std::exception&) { return 7; }
    }
    try {
        const auto id = QUuid::createUuid().toString();
        auto lease = std::make_unique<jam2::audio::AsioDriverLease>(id.toStdString());
        auto child = [&] {
            QProcess process; process.start(QCoreApplication::applicationFilePath(), {"--child", id});
            if (!process.waitForStarted(3000) || !process.waitForFinished(3000) || process.exitStatus() != QProcess::NormalExit)
                throw std::runtime_error("ASIO ownership probe did not finish");
            return process.exitCode();
        };
        if (child() != 7) throw std::runtime_error("second Jam2 process acquired an owned ASIO driver");
        lease.reset();
        if (child() != 0) throw std::runtime_error("driver ownership was not released for the next process");
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
