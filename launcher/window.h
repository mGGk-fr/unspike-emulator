#pragma once
#include "catalog.h"
#include "run.h"
#ifdef UNSPIKE_HAS_PATCHER
#include "prepare.h"
#endif

#include <QFile>
#include <QMainWindow>

class QProcess;
#include <atomic>
#include <mutex>
#include <thread>

class QButtonGroup;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QStackedWidget;
class QTableWidget;
class QTimer;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QString root);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void buildMenu();
    void buildTest();
    void buildWizard();
    void buildTables();
    void buildConfig();
    void buildKeys();
    void buildAbout();
    void go(int page);
    void refreshMenu();
    void refreshRoms();
    void refreshStatus();
    void updateRunButtons();
    void rescan();
    void scanWorker();
    void compressSelected();
    void startGame();
    void stopGame();
    void readEngine();
    void engineFinished(int code);
    void saveNow();
    void openPath(const QString& path);
    QString pickFile(const QString& filter, const QString& title, const QString& dirKey);
    void remember(const QString& key, const QString& file);

    void wizGo(int step);
    void wizFill();
    void wzShowChanged(int which);
    bool romReady(int card, QString* path = nullptr) const;
    void wzPick(bool image);
    void wzWorkerRom(QString src);
    void wzWorkerTable(QString src, QStringList only, QString base);
    void wzProgress(const QString& phase, quint64 done, quint64 total, const QString& line, bool doneFlag, bool ok, const QString& err);
    void fillTables();
    void updateTables(bool all);

    QString root_;
    Catalog cat_;
    Settings settings_;
    unsigned keys_[kKeyCount]{};
    QVector<RomRow> roms_;
    mutable std::mutex romMu_;
    std::atomic<bool> scanning_{false}, scanCancel_{false};
    std::thread scan_;
    std::atomic<bool> busy_{false}, jobCancel_{false};
    std::thread job_;
    QProcess* engine_ = nullptr;
    QString runningTitle_;
    qint64 started_ = 0;
    LogWatch watch_;
    QFile logFile_;
    int romShow_ = 0;
    int wizShow_ = 0;
    int wizStep_ = 0;
    int wizCard_ = -1;
    int wizTable_ = 0;
    bool wizRomOk_ = false;
    bool wizTableOk_ = false;
    QString wizRomPath_, wizVpxPath_;
#ifdef UNSPIKE_HAS_PATCHER
    QVector<TableRow> tables_;
#endif

    QStackedWidget* stack_ = nullptr;
    QLabel *testBlurb_ = nullptr, *tablesBlurb_ = nullptr, *testInfo_ = nullptr;
    QLabel *status_ = nullptr, *wizTitle_ = nullptr, *wizBody_ = nullptr;
    QTableWidget *romsView_ = nullptr, *wizGames_ = nullptr, *keysView_ = nullptr, *tablesView_ = nullptr;
    QPushButton *startBtn_ = nullptr, *stopBtn_ = nullptr, *compressBtn_ = nullptr;
    QPushButton *romAll_ = nullptr, *romHave_ = nullptr, *romNeed_ = nullptr;
    QPushButton *wzAll_ = nullptr, *wzNeed_ = nullptr, *wzHave_ = nullptr;
    QPushButton *wzPrev_ = nullptr, *wzNext_ = nullptr, *wzCancel_ = nullptr, *wzLink_ = nullptr, *wzPick_ = nullptr, *wzPickImg_ = nullptr;
    QPushButton *wzOpen_ = nullptr, *wzCopy_ = nullptr;
    QPlainTextEdit *log_ = nullptr, *wizReport_ = nullptr;
    QLineEdit *filter_ = nullptr, *extra_ = nullptr, *wizPath_ = nullptr;
    QProgressBar* wizBar_ = nullptr;
    QWidget *wizGameRow_ = nullptr, *wizTableBox_ = nullptr;
    class QComboBox* wizTables_ = nullptr;
    QCheckBox *display_ = nullptr, *splash_ = nullptr, *verbose_ = nullptr, *strace_ = nullptr, *perf_ = nullptr;
    QCheckBox *hwvideo_ = nullptr, *hz_ = nullptr, *azahar_ = nullptr, *dof_ = nullptr, *noGlass_ = nullptr;
    QTimer* timer_ = nullptr;
    bool engineOk_ = false;
};
