#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#ifdef Q_OS_MACOS
#include "UpdateLauncher.hpp"
#endif

#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

QByteArray read(const QString& path)
{
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "could not read release artifact");
    return file.readAll();
}

QByteArray run(const QString& program, const QStringList& arguments, bool success = true)
{
    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    process.start(program, arguments);
    require(process.waitForStarted(), "release validation process did not start");
    if (!process.waitForFinished(90000)) {
        process.kill();
        process.waitForFinished();
        throw std::runtime_error("release validation process timed out");
    }
    const QByteArray output = process.readAll();
    const bool ok = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    if (ok != success) {
        std::cerr << output.constData();
        throw std::runtime_error("unexpected release validation exit status");
    }
    return output;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    try {
        require(argc == 6, "expected CMake, config, package script, executable and version");
        const QString cmake = QString::fromLocal8Bit(argv[1]);
        const QString config = QString::fromLocal8Bit(argv[2]);
        const QString script = QString::fromLocal8Bit(argv[3]);
        const QString executable = QString::fromLocal8Bit(argv[4]);
        const QString version = QString::fromLocal8Bit(argv[5]);
        require(QString::fromUtf8(run(executable, {QStringLiteral("--version")})).trimmed()
                == QStringLiteral("Jam2 ") + version,
            "public executable reports the compiled release version");

        const QString workspace = QDir(QFileInfo(config).absolutePath()).filePath(
            QStringLiteral("test-artifacts"));
        require(QDir().mkpath(workspace), "could not create build-local test workspace");
        QTemporaryDir temporary(QDir(workspace).filePath(QStringLiteral("release-package-XXXXXX")));
        require(temporary.isValid(), "could not create isolated package output");
        const QString output = temporary.filePath(QStringLiteral("dist"));
        run(cmake, {QStringLiteral("-DJAM2_PACKAGE_CONFIG=") + config,
            QStringLiteral("-DJAM2_PACKAGE_OUTPUT=") + output,
            QStringLiteral("-DJAM2_INCLUDE_MODELS=OFF"), QStringLiteral("-P"), script});
#ifdef Q_OS_MACOS
        const QDir bundle(QFileInfo(executable).absolutePath() + QStringLiteral("/../.."));
        const QString developmentMarker = QDir(QFileInfo(bundle.absolutePath()).absolutePath())
            .filePath(QStringLiteral(".jam2-development-data"));
        require(QFileInfo(developmentMarker).isFile(), "source builds retain their local-data marker after packaging");
        // Verify the private helpers independently as well as the enclosing
        // bundle: macdeployqt's own signing can omit Contents/Helpers.
        for (const QString& helper : {QStringLiteral("jamtaster-worker"), QStringLiteral("jam2-plugin-worker"), QStringLiteral("jam2-updater")}) {
            run(QStringLiteral("/usr/bin/codesign"), {QStringLiteral("--verify"), QStringLiteral("--strict"),
                bundle.filePath(QStringLiteral("Contents/Helpers/") + helper)});
        }
        run(QStringLiteral("/usr/bin/codesign"), {QStringLiteral("--verify"), QStringLiteral("--deep"),
            QStringLiteral("--strict"), bundle.absolutePath()});
#endif
#ifdef Q_OS_WIN
        const QString name = QStringLiteral("Jam2-windows.zip");
#else
        const QString name = QStringLiteral("Jam2-macos.pkg");
#endif
        const QString archive = QDir(output).filePath(name);
        const auto metadata = QJsonDocument::fromJson(read(archive + QStringLiteral(".json"))).object();
        require(metadata.value(QStringLiteral("version")).toString() == version &&
                metadata.value(QStringLiteral("tag")).toString() == QStringLiteral("v") + version,
            "archive metadata pins the compiled version and release tag");
        QFile zip(archive);
        require(zip.open(QIODevice::ReadOnly), "application ZIP exists");
        QCryptographicHash hash(QCryptographicHash::Sha256);
        require(hash.addData(&zip), "application ZIP hash can be computed");
        require(metadata.value(QStringLiteral("bytes")).toVariant().toLongLong() == zip.size() &&
                metadata.value(QStringLiteral("sha256")).toString().toLatin1() == hash.result().toHex(),
            "archive metadata matches the finished ZIP bytes");
        zip.close();
        QByteArrayList entries;
        QString modelsManifest;
#ifdef Q_OS_MACOS
        const QString expanded = temporary.filePath(QStringLiteral("expanded"));
        run(QStringLiteral("/usr/sbin/pkgutil"), {QStringLiteral("--expand-full"), archive, expanded});
        const QString payload = QDir(expanded).filePath(QStringLiteral("Jam2.component.pkg/Payload"));
        QDirIterator files(payload, QDir::Files | QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
            QDirIterator::Subdirectories);
        while (files.hasNext()) entries << QDir(payload).relativeFilePath(files.next()).toUtf8();
        require(entries.contains("Applications/Jam2.app/Contents/Helpers/jam2-updater") &&
                entries.contains("Applications/Jam2.app/Contents/Resources/licenses/miniz-LICENSE.txt"),
            "PKG installs the self-contained app and its notices into Applications");
        for (const QByteArray& entry : entries)
            require(!entry.contains(".jam2-development-data"), "PKG never enables source-build local data");
        modelsManifest = QDir(payload).filePath(QStringLiteral("Applications/Jam2.app/Contents/Resources/models.json"));
        require(QFileInfo::exists(modelsManifest), "PKG keeps the model requirement manifest inside the app");
        require(entries.contains("Applications/Jam2.app/Contents/Frameworks/QtCore.framework/Versions/A/QtCore") &&
                entries.contains("Applications/Jam2.app/Contents/Frameworks/QtNetwork.framework/Versions/A/QtNetwork") &&
                (entries.contains("Applications/Jam2.app/Contents/PlugIns/tls/libqsecuretransportbackend.dylib") ||
                 entries.contains("Applications/Jam2.app/Contents/PlugIns/tls/libqopensslbackend.dylib")),
            "PKG carries the updater's Qt frameworks and a socket TLS backend");
        require(entries.contains("Applications/Jam2.app/Contents/Frameworks/QtMultimedia.framework/Versions/A/QtMultimedia") &&
                entries.contains("Applications/Jam2.app/Contents/Frameworks/QtMultimediaWidgets.framework/Versions/A/QtMultimediaWidgets"),
            "PKG carries webcam capture and presentation frameworks");
        const QString runtime = temporary.filePath(QStringLiteral("writable runtime"));
        require(QDir().mkpath(runtime), "create independent updater staging root");
        const QString helper = jam2::update::prepareHelper(runtime, QFileInfo(bundle.absolutePath()).absolutePath());
        const auto helperOutput = run(helper, {QStringLiteral("--root"), runtime, QStringLiteral("--version"), version,
            QStringLiteral("--install-staged"), QStringLiteral("--prepare-only")}, false);
        require(helperOutput.contains("\"tls_available\":true"), "deployed PKG runtime loads TLS from its temporary helper layout");
        const auto distribution = read(QDir(expanded).filePath(QStringLiteral("Distribution")));
        require(distribution.contains("must-close") && distribution.contains("com.jam2.app"),
            "Installer requires running Jam2 instances to close");
#else
        entries = run(cmake, {QStringLiteral("-E"), QStringLiteral("tar"),
            QStringLiteral("tf"), archive}).split('\n');
        require(entries.contains("version.txt") && entries.contains("package-manifest.json") &&
                entries.contains("models.json"), "application ZIP carries its version and manifests");
        require(entries.contains("licenses/miniz-LICENSE.txt"), "release package includes the ZIP reader's license");
        require(entries.contains("components/updater/jam2-updater.exe") &&
                entries.contains("tls/qschannelbackend.dll"), "Windows release carries updater and native TLS backend");
        require(entries.contains("Qt6Multimedia.dll") && entries.contains("Qt6MultimediaWidgets.dll") && entries.contains("multimedia/windowsmediaplugin.dll"),
            "Windows release carries native camera capture dependencies");
        for (const auto& runtime : {"msvcp140.dll", "msvcp140_1.dll", "msvcp140_2.dll",
                "msvcp140_atomic_wait.dll", "msvcp140_codecvt_ids.dll", "vcruntime140.dll",
                "vcruntime140_1.dll", "concrt140.dll"}) {
            require(entries.contains(runtime), "Windows release carries the complete selected C++ runtime");
        }
        const QString extracted = temporary.filePath(QStringLiteral("extracted"));
        require(QDir().mkpath(extracted), "could not create manifest inspection directory");
        run(cmake, {QStringLiteral("-E"), QStringLiteral("chdir"), extracted, cmake,
            QStringLiteral("-E"), QStringLiteral("tar"), QStringLiteral("xf"), archive,
            QStringLiteral("models.json")});
        modelsManifest = QDir(extracted).filePath(QStringLiteral("models.json"));
#endif
        const auto models = QJsonDocument::fromJson(read(modelsManifest)).object();
        require(models.value(QStringLiteral("archive_root")).toString() == QStringLiteral("models/"),
            "application manifest pins the standalone models archive layout");
        bool hasJiang = false, hasExplore = false;
        for (const auto& file : models.value(QStringLiteral("files")).toArray()) {
            const QString modelName = file.toObject().value(QStringLiteral("path")).toString();
            require(modelName != QStringLiteral("chordmini_btc.onnx"), "manifest excludes obsolete ChordMini weights");
            if (modelName == QStringLiteral("jiang.onnx")) hasJiang = true;
            if (modelName == QStringLiteral("explore_this.onnx")) hasExplore = true;
        }
        require(hasExplore, "application pins the Explore This rhythm graph");
        require(hasJiang, "application pins a model package with Jiang");
        for (const QByteArray& entry : entries) {
            require(!entry.endsWith(".onnx") && !entry.startsWith("settings/") &&
                    !entry.startsWith("tracks/") && !entry.startsWith("songs/") &&
                    !entry.startsWith("update/") && !entry.startsWith("logs/") &&
                    !entry.startsWith("cache/") && !entry.startsWith("temp/") &&
                    !entry.contains("..") && !entry.startsWith('/'),
                "application archive excludes weights, user data and escaping paths");
        }
        require(!QFile::exists(QDir(output).filePath(QStringLiteral("Jam2-models.zip"))),
            "models are not packaged unless requested");

        // Exercise the production packager's rejection before it can include weights.
        const QString rejectedConfig = temporary.filePath(QStringLiteral("rejected.cmake"));
        QFile changed(rejectedConfig);
        require(changed.open(QIODevice::WriteOnly), "could not write invalid package configuration");
        changed.write(read(config));
        changed.write("\nlist(APPEND JAM2_PACKAGE_APP_FILES components/jamtaster/models/beat_this.onnx)\n");
        changed.close();
        const auto rejected = run(cmake, {QStringLiteral("-DJAM2_PACKAGE_CONFIG=") + rejectedConfig,
            QStringLiteral("-DJAM2_PACKAGE_OUTPUT=") + temporary.filePath(QStringLiteral("rejected")),
            QStringLiteral("-P"), script}, false);
        require(rejected.contains("Model weights or user data") || rejected.contains("Missing or nonportable"),
            "a declared model payload cannot enter the app archive");
        require(!QFile::exists(temporary.filePath(QStringLiteral("rejected/") + name)),
            "invalid payload does not produce an application ZIP");
        std::cout << "Release packaging tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Release packaging failure: " << error.what() << '\n';
        return 1;
    }
}
