#include "window.h"

#include "run.h"

#include <QApplication>
#include <QCoreApplication>

#include <cstring>

namespace {

bool headlessArgs(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--vpx") == 0 || std::strcmp(argv[i], "--command") == 0) return true;
    }
    return false;
}

int runHeadless(const QStringList& args) {
    QString game, handoff, card, out;
    for (int i = 1; i < args.size(); ++i) {
        if (args[i] == QLatin1String("--vpx") && i + 1 < args.size()) game = args[++i];
        else if (args[i] == QLatin1String("--handoff") && i + 1 < args.size()) handoff = args[++i];
        else if (args[i] == QLatin1String("--command") && i + 2 < args.size()) {
            card = args[++i];
            out = args[++i];
        }
    }
    const QString root = QCoreApplication::applicationDirPath();
    if (!card.isEmpty()) return commandMain(root, card, out);
    if (!game.isEmpty()) return vpxMain(root, game, handoff);
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    if (headlessArgs(argc, argv)) {
        QCoreApplication app(argc, argv);
        return runHeadless(app.arguments());
    }
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("UnSpike"));
    MainWindow window(QCoreApplication::applicationDirPath());
    window.show();
    return app.exec();
}
