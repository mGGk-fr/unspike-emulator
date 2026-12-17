#include "window.h"

#include "ini.h"
#include "rom_import.h"
#include "rom_slim.h"

#ifdef UNSPIKE_HAS_PATCHER
#include "prepare.h"
#endif
#ifdef UNSPIKE_WINDOWS
#include "win32.h"
#endif

#include "../engine/version.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEnterEvent>
#include <QFileDialog>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFrame>
#include <QGuiApplication>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QStyle>
#include <QTableWidget>
#include <QTextCursor>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <array>

#ifdef UNSPIKE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

const char* kStyle = R"(
QWidget { color: #f2f2f4; font-size: 13px; background: transparent; }
QDialog, QMessageBox { background: #1c1e24; }
QLabel#title { font-size: 22px; font-weight: 600; background: transparent; }
QLabel#muted, QLabel#blurb { color: #9aa0a8; background: transparent; }
QLabel#section { color: #9aa0a8; font-size: 11px; font-weight: 600; letter-spacing: 0.6px; background: transparent; }
QLabel#cardTitle { font-size: 15px; font-weight: 600; background: transparent; }
QPushButton { background: #2a2d33; color: #f2f2f4; border: 1px solid #3c4048; border-radius: 8px; padding: 8px 14px; }
QPushButton:hover { background: #343840; border-color: #ff5a36; }
QPushButton:disabled { color: #6c717a; background: #22252a; border-color: #2c2f36; }
QPushButton[primary="true"] { background: #ff5a36; color: white; border: 1px solid #ff5a36; font-weight: 600; }
QPushButton[primary="true"]:hover { background: #ff7456; }
QPushButton#link { background: transparent; border: none; color: #ff5a36; padding: 0; font-weight: 600; }
QPushButton#link:hover { color: #ffb199; background: transparent; }
QWidget#segment { background: #22252b; border: 1px solid #3c4048; border-radius: 10px; }
QPushButton#seg { background: transparent; border: none; border-radius: 8px; padding: 6px 10px; }
QPushButton#seg:hover { background: #343840; border: none; }
QPushButton#seg[primary="true"] { background: #ff5a36; color: white; font-weight: 600; }
QPushButton#seg[primary="true"]:hover { background: #ff7456; }
QFrame#card { background: rgba(36, 38, 44, 210); border: 1px solid #3c4048; border-radius: 14px; }
QTableWidget { background: rgba(28, 30, 36, 170); border: 1px solid #3c4048; border-radius: 12px; gridline-color: transparent; }
QTableWidget::item { border: none; padding: 8px 10px; }
QTableWidget::item:selected { background: #343842; color: #f2f2f4; }
QTableWidget::item:hover { background: #2c3038; }
QHeaderView::section { background: transparent; color: #9aa0a8; border: none; padding: 8px 10px; font-weight: 600; }
QPlainTextEdit, QLineEdit, QComboBox { background: #22252b; color: #f2f2f4; border: 1px solid #3c4048; border-radius: 10px; padding: 6px 8px; }
QCheckBox { spacing: 8px; background: transparent; }
QCheckBox::indicator { width: 16px; height: 16px; border-radius: 4px; border: 1px solid #5a5e66; background: #1a1c22; }
QCheckBox::indicator:checked { background: #ff5a36; border-color: #ff5a36; }
QProgressBar { background: #22252b; border: 1px solid #3c4048; border-radius: 6px; text-align: center; }
QProgressBar::chunk { background: #ff5a36; border-radius: 5px; }
QScrollArea { border: none; background: transparent; }
)";

class Shell : public QWidget {
public:
    explicit Shell(QWidget* parent = nullptr) : QWidget(parent) {}

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        QLinearGradient g(0, 0, 0, height());
        g.setColorAt(0, QColor(QStringLiteral("#221c22")));
        g.setColorAt(0.45, QColor(QStringLiteral("#16181e")));
        g.setColorAt(1, QColor(QStringLiteral("#101218")));
        p.fillRect(rect(), g);
        QRadialGradient glow(width() * 0.82, -height() * 0.05, qMax(width(), height()) * 0.85);
        glow.setColorAt(0, QColor(255, 90, 54, 70));
        glow.setColorAt(0.45, QColor(255, 90, 54, 18));
        glow.setColorAt(1, QColor(255, 90, 54, 0));
        p.fillRect(rect(), glow);
    }
};

class MenuCard : public QAbstractButton {
public:
    MenuCard(const QString& icon, const QString& title, QLabel* subtitle, bool quiet, QWidget* parent = nullptr)
        : QAbstractButton(parent), quiet_(quiet) {
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMinimumHeight(quiet ? 58 : 72);
        auto* h = new QHBoxLayout(this);
        h->setContentsMargins(16, 10, 14, 10);
        h->setSpacing(12);
        auto* mark = new QLabel(icon);
        QFont glyph(QStringLiteral("Segoe MDL2 Assets"), quiet ? 14 : 16);
        if (!glyph.exactMatch()) glyph = QFont(QStringLiteral("Segoe UI Symbol"), 14);
        mark->setFont(glyph);
        mark->setFixedWidth(28);
        mark->setAlignment(Qt::AlignCenter);
        const QString family = QStringLiteral("font-family:\"Segoe MDL2 Assets\";");
        mark->setStyleSheet(family + (quiet ? QStringLiteral("color:#9aa0a8;font-size:16px;")
                                            : QStringLiteral("color:#ff5a36;font-size:18px;")));
        auto* text = new QVBoxLayout;
        text->setSpacing(0);
        auto* name = new QLabel(title);
        name->setObjectName(QStringLiteral("cardTitle"));
        if (quiet) name->setStyleSheet(QStringLiteral("color:#c6c8ce;"));
        text->addWidget(name);
        if (subtitle) {
            subtitle->setObjectName(QStringLiteral("blurb"));
            text->addWidget(subtitle);
        }
        h->addWidget(mark);
        h->addLayout(text, 1);
        auto* chev = new QLabel(QString(QChar(0xE76C)));
        chev->setFont(glyph);
        chev->setStyleSheet(QStringLiteral("font-family:\"Segoe MDL2 Assets\";color:#8b909a;font-size:14px;"));
        h->addWidget(chev);
        const auto labels = findChildren<QWidget*>();
        for (QWidget* child : labels) child->setAttribute(Qt::WA_TransparentForMouseEvents);
    }

protected:
    void enterEvent(QEnterEvent* e) override {
        hot_ = true;
        update();
        QAbstractButton::enterEvent(e);
    }
    void leaveEvent(QEvent* e) override {
        hot_ = false;
        update();
        QAbstractButton::leaveEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(r, 12, 12);
        const QColor fill = hot_ ? QColor(QStringLiteral("#2e323a")) : QColor(quiet_ ? "#1b1d22" : "#24262c");
        p.fillPath(path, fill);
        p.setPen(QPen(hot_ ? QColor(QStringLiteral("#ff5a36")) : QColor(QStringLiteral("#3c4048")), 1));
        p.drawPath(path);
        if (hot_ && !quiet_) p.fillRect(QRectF(r.left() + 1, r.top() + 16, 3, r.height() - 32), QColor(QStringLiteral("#ff5a36")));
    }

private:
    bool quiet_ = false;
    bool hot_ = false;
};

class PillDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        opt.state &= ~QStyle::State_HasFocus;
        if (index.column() != 1) {
            QStyledItemDelegate::paint(p, opt, index);
            return;
        }
        const QWidget* w = opt.widget;
        if (w) w->style()->drawPrimitive(QStyle::PE_PanelItemViewItem, &opt, p, w);
        const QString text = index.data().toString();
        if (text.isEmpty()) return;
        QColor ink(QStringLiteral("#c6c8ce"));
        QColor wash(90, 94, 102, 50);
        if (text.startsWith(QLatin1String("ready")) || text == QLatin1String("up to date")) {
            ink = QColor(QStringLiteral("#5CD18A"));
            wash = QColor(92, 209, 138, 36);
        } else if (text.startsWith(QLatin1String("checking"))) {
            ink = QColor(QStringLiteral("#ff5a36"));
            wash = QColor(255, 90, 54, 36);
        } else if (text.startsWith(QLatin1String("MD5")) || text == QLatin1String("to update")) {
            ink = QColor(QStringLiteral("#E6B35A"));
            wash = QColor(230, 179, 90, 36);
        }
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        QFont f = opt.font;
        f.setPointSizeF(qMax(8.0, f.pointSizeF() - 0.5));
        p->setFont(f);
        const QFontMetrics fm(f);
        const int padX = 8;
        const int wText = fm.horizontalAdvance(text);
        const int h = qMax(18, fm.height() + 4);
        QRect pill(opt.rect.right() - wText - padX * 2 - 8, opt.rect.center().y() - h / 2, wText + padX * 2, h);
        if (pill.left() < opt.rect.left() + 4) pill.setLeft(opt.rect.left() + 4);
        QPainterPath path;
        path.addRoundedRect(pill, h / 2.0, h / 2.0);
        p->fillPath(path, wash);
        p->setPen(ink);
        p->drawText(pill, Qt::AlignCenter, text);
        p->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (index.column() != 1) return QStyledItemDelegate::sizeHint(option, index);
        const QString text = index.data().toString();
        QFont f = option.font;
        f.setPointSizeF(qMax(8.0, f.pointSizeF() - 0.5));
        const int textW = text.isEmpty() ? 0 : QFontMetrics(f).horizontalAdvance(text);
        return QSize(textW + 36, qMax(28, option.fontMetrics.height() + 12));
    }
};

QPixmap loadLogo() {
#ifdef UNSPIKE_WINDOWS
    if (HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(101), RT_RCDATA)) {
        if (HGLOBAL mem = LoadResource(nullptr, res)) {
            const auto* bytes = static_cast<const uchar*>(LockResource(mem));
            const QImage img = QImage::fromData(bytes, int(SizeofResource(nullptr, res)));
            if (!img.isNull()) return QPixmap::fromImage(img);
        }
    }
#endif
    const QString base = QCoreApplication::applicationDirPath();
    for (const QString& rel : {QStringLiteral("assets/logo.png"), QStringLiteral("../assets/logo.png")}) {
        QPixmap pix(QDir(base).filePath(rel));
        if (!pix.isNull()) return pix;
    }
    return {};
}

QWidget* pageShell() {
    auto* w = new QWidget;
    w->setObjectName(QStringLiteral("page"));
    return w;
}

QVBoxLayout* pageLayout(QWidget* w) {
    auto* v = new QVBoxLayout(w);
    v->setContentsMargins(22, 16, 22, 18);
    v->setSpacing(10);
    return v;
}

QPushButton* menuLink() {
    auto* b = new QPushButton(QStringLiteral("‹  Main menu"));
    b->setObjectName(QStringLiteral("link"));
    b->setCursor(Qt::PointingHandCursor);
    b->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    return b;
}

QLabel* pageTitle(const QString& text) {
    auto* l = new QLabel(text);
    l->setObjectName(QStringLiteral("title"));
    return l;
}

QWidget* segments(std::initializer_list<QPushButton*> buttons) {
    auto* box = new QWidget;
    box->setObjectName(QStringLiteral("segment"));
    auto* h = new QHBoxLayout(box);
    h->setContentsMargins(3, 3, 3, 3);
    h->setSpacing(2);
    for (auto* b : buttons) {
        b->setObjectName(QStringLiteral("seg"));
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        h->addWidget(b);
    }
    return box;
}

void polishList(QTableWidget* t, bool pills) {
    t->setShowGrid(false);
    t->setFrameShape(QFrame::NoFrame);
    t->setAlternatingRowColors(false);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->verticalHeader()->setVisible(false);
    t->setFocusPolicy(Qt::StrongFocus);
    t->viewport()->setAttribute(Qt::WA_Hover);
    QPalette pal = t->palette();
    pal.setColor(QPalette::Base, QColor(QStringLiteral("#1c1e24")));
    pal.setColor(QPalette::Highlight, QColor(QStringLiteral("#343842")));
    pal.setColor(QPalette::HighlightedText, QColor(QStringLiteral("#f2f2f4")));
    t->setPalette(pal);
    if (pills) t->setItemDelegate(new PillDelegate(t));
}

QFrame* card(const QString& heading) {
    auto* f = new QFrame;
    f->setObjectName(QStringLiteral("card"));
    auto* v = new QVBoxLayout(f);
    v->setContentsMargins(16, 14, 16, 14);
    v->setSpacing(8);
    auto* h = new QLabel(heading.toUpper());
    h->setObjectName(QStringLiteral("section"));
    v->addWidget(h);
    return f;
}

void setPrimary(QPushButton* b, bool on) {
    b->setProperty("primary", on);
    b->style()->unpolish(b);
    b->style()->polish(b);
}

class KeyGrab : public QDialog {
public:
    unsigned vk = 0;
    bool got = false;
    explicit KeyGrab(QWidget* parent) : QDialog(parent) {
        setWindowTitle(QStringLiteral("Press a key"));
        auto* v = new QVBoxLayout(this);
        v->addWidget(new QLabel(QStringLiteral("Press the key for this button. Esc cancels.")));
        setModal(true);
    }

protected:
    void keyPressEvent(QKeyEvent* e) override {
        if (e->isAutoRepeat()) return;
        if (e->key() == Qt::Key_Escape) {
            reject();
            return;
        }
#ifdef UNSPIKE_WINDOWS
        vk = unsigned(e->nativeVirtualKey());
#else
        const int k = e->key();
        if (k >= Qt::Key_0 && k <= Qt::Key_9) vk = unsigned('0' + (k - Qt::Key_0));
        else if (k >= Qt::Key_A && k <= Qt::Key_Z) vk = unsigned('A' + (k - Qt::Key_A));
        else if (k >= Qt::Key_F1 && k <= Qt::Key_F24) vk = 0x70 + unsigned(k - Qt::Key_F1);
        else if (k == Qt::Key_Shift) vk = 0xA0;
        else if (k == Qt::Key_Control) vk = 0xA2;
        else if (k == Qt::Key_Alt) vk = 0xA4;
        else if (k == Qt::Key_Return) vk = 0x0D;
        else if (k == Qt::Key_Space) vk = 0x20;
        else if (k == Qt::Key_End) vk = 0x23;
        else if (k == Qt::Key_Home) vk = 0x24;
        else vk = unsigned(k & 0xFF);
#endif
        got = vk != 0;
        accept();
    }
};

QString gb(quint64 b) { return QStringLiteral("%1 GB").arg(b / 1e9, 0, 'f', 1); }

}  // namespace

MainWindow::MainWindow(QString root) : root_(std::move(root)) {
    QFont ui(QStringLiteral("Segoe UI"));
    if (!QFontInfo(ui).family().startsWith(QLatin1String("Segoe"))) ui = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    ui.setPointSize(10);
    QApplication::setFont(ui);
    setStyleSheet(QString::fromLatin1(kStyle));
    setWindowTitle(QString::fromUtf8(UNSPIKE_NAME));
    resize(540, 720);
    setMinimumWidth(320);
    cat_ = loadCatalog();
    settings_ = loadSettings(root_);
    loadKeys(root_, keys_);
    ensureDirs(root_);
    engineOk_ = enginePresent(root_, settings_);
    engine_ = new QProcess(this);
    engine_->setProcessChannelMode(QProcess::MergedChannels);
    engine_->setStandardInputFile(QProcess::nullDevice());
    connect(engine_, &QProcess::readyReadStandardOutput, this, &MainWindow::readEngine);
    connect(engine_, &QProcess::finished, this, &MainWindow::engineFinished);

    auto* shell = new Shell;
    stack_ = new QStackedWidget;
    auto* shellLay = new QVBoxLayout(shell);
    shellLay->setContentsMargins(0, 0, 0, 0);
    shellLay->addWidget(stack_);
    setCentralWidget(shell);
    buildMenu();
    buildTest();
    buildWizard();
    buildTables();
    buildConfig();
    buildKeys();
    buildAbout();
    go(0);
    timer_ = new QTimer(this);
    connect(timer_, &QTimer::timeout, this, [this] {
        if (scanning_) refreshRoms();
        if (engine_->state() != QProcess::NotRunning || scanning_) refreshStatus();
    });
    timer_->start(200);
    QTimer::singleShot(0, this, [this] { rescan(); });
#ifdef UNSPIKE_WINDOWS
    QTimer::singleShot(200, this, [this] {
        const platform::RegNote n = platform::registration(root_);
        if (!n.needed) return;
        if (QMessageBox::question(this, QStringLiteral("UnSpike: Visual Pinball connector"), n.text) != QMessageBox::Yes) return;
        const QString dll = QDir(root_).filePath(QStringLiteral("unspike-vpx.dll"));
        if (platform::registerDll(dll))
            QMessageBox::information(this, QStringLiteral("UnSpike: Visual Pinball connector"),
                                     QStringLiteral("UnSpike.Controller now points at this folder's unspike-vpx.dll."));
        else
            QMessageBox::warning(this, QStringLiteral("UnSpike: Visual Pinball connector"),
                                 QStringLiteral("unspike-vpx.dll could not be registered. Run register-vpx.exe in this folder and choose Update."));
    });
#endif
}

MainWindow::~MainWindow() {
    scanCancel_ = true;
    jobCancel_ = true;
    if (scan_.joinable()) scan_.join();
    if (job_.joinable()) job_.join();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    scanCancel_ = true;
    jobCancel_ = true;
    if (scan_.joinable()) scan_.join();
    if (job_.joinable()) job_.join();
    if (engine_->state() != QProcess::NotRunning) {
        engine_->kill();
        engine_->waitForFinished(2000);
    }
    saveNow();
    QMainWindow::closeEvent(event);
}

void MainWindow::buildMenu() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    v->setSpacing(8);
    const QPixmap logo = loadLogo();
    if (!logo.isNull()) {
        auto* mark = new QLabel;
        mark->setPixmap(logo.scaledToHeight(46, Qt::SmoothTransformation));
        mark->setAlignment(Qt::AlignLeft);
        v->addWidget(mark);
    } else {
        auto* title = new QLabel(QStringLiteral("UnSpike"));
        title->setObjectName(QStringLiteral("title"));
        v->addWidget(title);
    }
    auto* tag = new QLabel(QString::fromUtf8(UNSPIKE_VERSION));
    tag->setObjectName(QStringLiteral("muted"));
    v->addWidget(tag);
    v->addSpacing(6);
    testBlurb_ = new QLabel(QStringLiteral("Looking for card images..."));
    tablesBlurb_ = new QLabel(QStringLiteral("Visual Pinball tables and their patch"));
    struct Item { const char16_t* icon; QString title; QLabel* sub; bool quiet; int page; };
    const Item items[] = {
        {u"\uE768", QStringLiteral("Test"), testBlurb_, false, 1},
        {u"\uE710", QStringLiteral("Add game"), nullptr, false, 2},
        {u"\uE8FD", QStringLiteral("Tables"), tablesBlurb_, false, 3},
        {u"\uE713", QStringLiteral("Config"), nullptr, false, 4},
        {u"\uE946", QStringLiteral("About"), nullptr, false, 6},
    };
    for (const Item& it : items) {
        QLabel* sub = it.sub;
        if (!sub && it.page == 2) sub = new QLabel(QStringLiteral("Card image and table, step by step"));
        if (!sub && it.page == 4) sub = new QLabel(QStringLiteral("Display, keys and options"));
        if (!sub && it.page == 6) sub = new QLabel(QStringLiteral("Version and credits"));
        auto* cardBtn = new MenuCard(QString::fromUtf16(it.icon), it.title, sub, false);
        const int page = it.page;
        connect(cardBtn, &QAbstractButton::clicked, this, [this, page] { go(page); });
        v->addWidget(cardBtn);
    }
    v->addStretch(1);
    auto* exitSub = new QLabel(QStringLiteral("Close UnSpike"));
    auto* exit = new MenuCard(QString::fromUtf16(u"\uE7E8"), QStringLiteral("Exit"), exitSub, true);
    connect(exit, &QAbstractButton::clicked, this, &QWidget::close);
    v->addWidget(exit);
    stack_->addWidget(w);
    refreshMenu();
}

void MainWindow::buildTest() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    auto* back = menuLink();
    connect(back, &QPushButton::clicked, this, [this] { go(0); });
    v->addWidget(back, 0, Qt::AlignLeft);
    v->addWidget(pageTitle(QStringLiteral("Test")));
    testInfo_ = new QLabel;
    testInfo_->setObjectName(QStringLiteral("muted"));
    v->addWidget(testInfo_);
    romAll_ = new QPushButton(QStringLiteral("All"));
    romHave_ = new QPushButton(QStringLiteral("Installed"));
    romNeed_ = new QPushButton(QStringLiteral("To install"));
    setPrimary(romAll_, true);
    romAll_->setChecked(true);
    v->addWidget(segments({romAll_, romHave_, romNeed_}));
    connect(romAll_, &QPushButton::clicked, this, [this] { romShow_ = 0; refreshRoms(); });
    connect(romHave_, &QPushButton::clicked, this, [this] { romShow_ = 1; refreshRoms(); });
    connect(romNeed_, &QPushButton::clicked, this, [this] { romShow_ = 2; refreshRoms(); });
    romsView_ = new QTableWidget(0, 2);
    romsView_->setHorizontalHeaderLabels({QStringLiteral("Game"), QStringLiteral("Status")});
    romsView_->horizontalHeader()->setStretchLastSection(false);
    romsView_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    romsView_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    polishList(romsView_, true);
    v->addWidget(romsView_, 1);
    connect(romsView_, &QTableWidget::itemSelectionChanged, this, [this] { updateRunButtons(); refreshStatus(); });
    connect(romsView_, &QTableWidget::itemDoubleClicked, this, [this] { startGame(); });
    auto* row = new QHBoxLayout;
    startBtn_ = new QPushButton(QStringLiteral("Start"));
    stopBtn_ = new QPushButton(QStringLiteral("Stop"));
    compressBtn_ = new QPushButton(QStringLiteral("Compress"));
    auto* rescanBtn = new QPushButton(QStringLiteral("Rescan"));
    auto* nvram = new QPushButton(QStringLiteral("NVRAM"));
    setPrimary(startBtn_, true);
    row->addWidget(startBtn_);
    row->addWidget(stopBtn_);
    row->addWidget(compressBtn_);
    row->addWidget(rescanBtn);
    row->addWidget(nvram);
    v->addLayout(row);
    connect(startBtn_, &QPushButton::clicked, this, &MainWindow::startGame);
    connect(compressBtn_, &QPushButton::clicked, this, &MainWindow::compressSelected);
    connect(stopBtn_, &QPushButton::clicked, this, &MainWindow::stopGame);
    connect(rescanBtn, &QPushButton::clicked, this, &MainWindow::rescan);
    connect(nvram, &QPushButton::clicked, this, [this] {
        QString dir = QDir(root_).filePath(QStringLiteral("nvram"));
        const int row = romsView_->currentRow();
        if (row >= 0) {
            const int i = romsView_->item(row, 0)->data(Qt::UserRole).toInt();
            std::lock_guard lock(romMu_);
            if (i >= 0 && i < roms_.size() && roms_[i].card >= 0) dir = QDir(dir).filePath(cat_.cards[roms_[i].card].id);
        }
        openPath(dir);
    });
    status_ = new QLabel(QStringLiteral("Ready"));
    status_->setWordWrap(true);
    v->addWidget(status_);
    filter_ = new QLineEdit;
    filter_->setPlaceholderText(QStringLiteral("Filter the log"));
    v->addWidget(filter_);
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setMaximumBlockCount(4000);
    log_->setFont(QFont(QStringLiteral("Consolas"), 9));
    v->addWidget(log_, 1);
    auto* clear = new QPushButton(QStringLiteral("Clear"));
    connect(clear, &QPushButton::clicked, log_, &QPlainTextEdit::clear);
    v->addWidget(clear);
    if (!engineOk_) {
        startBtn_->setEnabled(false);
        startBtn_->setToolTip(QStringLiteral("Start is off: this system has no UnSpike engine."));
    }
    stack_->addWidget(w);
}

void MainWindow::buildWizard() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    auto* back = menuLink();
    connect(back, &QPushButton::clicked, this, [this] { if (!busy_) go(0); });
    v->addWidget(back, 0, Qt::AlignLeft);
    wizTitle_ = new QLabel(QStringLiteral("Which game?"));
    wizTitle_->setObjectName(QStringLiteral("title"));
    wizBody_ = new QLabel;
    wizBody_->setWordWrap(true);
    v->addWidget(wizTitle_);
    v->addWidget(wizBody_);
    wzAll_ = new QPushButton(QStringLiteral("All"));
    wzNeed_ = new QPushButton(QStringLiteral("Not Installed"));
    wzHave_ = new QPushButton(QStringLiteral("Already Installed"));
    wizGameRow_ = segments({wzAll_, wzNeed_, wzHave_});
    setPrimary(wzAll_, true);
    wzAll_->setChecked(true);
    connect(wzAll_, &QPushButton::clicked, this, [this] { wzShowChanged(0); });
    connect(wzNeed_, &QPushButton::clicked, this, [this] { wzShowChanged(1); });
    connect(wzHave_, &QPushButton::clicked, this, [this] { wzShowChanged(2); });
    v->addWidget(wizGameRow_);
    wizGames_ = new QTableWidget(0, 2);
    wizGames_->setHorizontalHeaderLabels({QStringLiteral("Game"), QStringLiteral("Status")});
    wizGames_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    wizGames_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    polishList(wizGames_, true);
    v->addWidget(wizGames_, 1);
    connect(wizGames_, &QTableWidget::itemSelectionChanged, this, [this] { if (wizStep_ == 0) wzNext_->setEnabled(wizGames_->currentRow() >= 0); });
    wizTableBox_ = new QWidget;
    auto* tr = new QHBoxLayout(wizTableBox_);
    tr->setContentsMargins(0, 0, 0, 0);
    wizTables_ = new QComboBox;
    tr->addWidget(wizTables_);
    v->addWidget(wizTableBox_);
    connect(wizTables_, &QComboBox::currentIndexChanged, this, [this](int i) { if (i >= 0) { wizTable_ = i; wizGo(2); } });
    wizBar_ = new QProgressBar;
    wizBar_->setTextVisible(true);
    v->addWidget(wizBar_);
    wizReport_ = new QPlainTextEdit;
    wizReport_->setReadOnly(true);
    v->addWidget(wizReport_, 1);
    wizPath_ = new QLineEdit;
    wizPath_->setReadOnly(true);
    v->addWidget(wizPath_);
    auto* row = new QHBoxLayout;
    wzLink_ = new QPushButton(QStringLiteral("Open the download page"));
    wzPick_ = new QPushButton(QStringLiteral("Extract a .zip"));
    wzPickImg_ = new QPushButton(QStringLiteral("Copy an image"));
    setPrimary(wzPick_, true);
    row->addWidget(wzLink_);
    row->addWidget(wzPick_);
    row->addWidget(wzPickImg_);
    v->addLayout(row);
    auto* nav = new QHBoxLayout;
    wzPrev_ = new QPushButton(QStringLiteral("Back"));
    wzNext_ = new QPushButton(QStringLiteral("Next"));
    wzCancel_ = new QPushButton(QStringLiteral("Cancel"));
    wzOpen_ = new QPushButton(QStringLiteral("Open folder"));
    wzCopy_ = new QPushButton(QStringLiteral("Copy path"));
    setPrimary(wzNext_, true);
    nav->addWidget(wzPrev_);
    nav->addWidget(wzNext_);
    nav->addWidget(wzCancel_);
    nav->addWidget(wzOpen_);
    nav->addWidget(wzCopy_);
    v->addLayout(nav);
    connect(wzPrev_, &QPushButton::clicked, this, [this] { if (wizStep_ > 0) wizGo(wizStep_ - 1); });
    connect(wzNext_, &QPushButton::clicked, this, [this] {
        if (wizStep_ == 0) {
            const int row = wizGames_->currentRow();
            if (row < 0) return;
            wizCard_ = wizGames_->item(row, 0)->data(Qt::UserRole).toInt();
            wizGo(1);
        } else if (wizStep_ == 3) {
            go(0);
        } else {
            wizGo(wizStep_ + 1);
        }
    });
    connect(wzCancel_, &QPushButton::clicked, this, [this] { jobCancel_ = true; wzCancel_->setEnabled(false); });
    connect(wzLink_, &QPushButton::clicked, this, [this] {
        if (wizCard_ < 0) return;
        const WizCard& w = cat_.wizard[wizCard_];
        QString url = wizStep_ == 2 && wizTable_ >= 0 && wizTable_ < w.tables.size() && !w.tables[wizTable_].url.isEmpty()
                          ? w.tables[wizTable_].url
                          : (wizStep_ == 2 && !w.tableUrl.isEmpty() ? w.tableUrl : w.romUrl);
        if (!url.isEmpty()) QDesktopServices::openUrl(QUrl(url));
    });
    connect(wzPick_, &QPushButton::clicked, this, [this] { wzPick(false); });
    connect(wzPickImg_, &QPushButton::clicked, this, [this] { wzPick(true); });
    connect(wzOpen_, &QPushButton::clicked, this, [this] { openPath(QFileInfo(wizPath_->text()).absolutePath()); });
    connect(wzCopy_, &QPushButton::clicked, this, [this] { QGuiApplication::clipboard()->setText(wizPath_->text()); });
    stack_->addWidget(w);
}

void MainWindow::buildTables() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    auto* back = menuLink();
    connect(back, &QPushButton::clicked, this, [this] { go(0); });
    v->addWidget(back, 0, Qt::AlignLeft);
    v->addWidget(pageTitle(QStringLiteral("Tables")));
#ifdef UNSPIKE_HAS_PATCHER
    tablesView_ = new QTableWidget(0, 2);
    tablesView_->setHorizontalHeaderLabels({QStringLiteral("Table"), QStringLiteral("Status")});
    tablesView_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    tablesView_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    polishList(tablesView_, true);
    v->addWidget(tablesView_, 1);
    auto* row = new QHBoxLayout;
    auto* update = new QPushButton(QStringLiteral("Update"));
    auto* all = new QPushButton(QStringLiteral("Update all"));
    auto* prep = new QPushButton(QStringLiteral("Prepare table"));
    auto* open = new QPushButton(QStringLiteral("vpx"));
    setPrimary(update, true);
    row->addWidget(update);
    row->addWidget(all);
    row->addWidget(prep);
    row->addWidget(open);
    v->addLayout(row);
    connect(update, &QPushButton::clicked, this, [this] { updateTables(false); });
    connect(all, &QPushButton::clicked, this, [this] { updateTables(true); });
    connect(prep, &QPushButton::clicked, this, [this] {
        const QString src = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"), QStringLiteral("The table you downloaded (it is only read)"),
                                     QStringLiteral("vpx_source_dir"));
        if (src.isEmpty()) return;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const PrepOut r = prepareOne(root_, src, {}, {}, {});
        QApplication::restoreOverrideCursor();
        fillTables();
        QMessageBox::information(this, QStringLiteral("UnSpike: Tables"),
                                 r.ok ? QStringLiteral("Prepared: %1").arg(r.dst)
                                      : QStringLiteral("Could not prepare the table.\n%1").arg(r.err));
    });
    connect(open, &QPushButton::clicked, this, [this] { openPath(QDir(root_).filePath(QStringLiteral("vpx"))); });
#else
    auto* note = new QLabel(QStringLiteral("Preparing a table is part of the Windows build. The list stays empty here."));
    note->setWordWrap(true);
    v->addWidget(note);
    v->addStretch(1);
#endif
    stack_->addWidget(w);
}

void MainWindow::buildConfig() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    auto* back = menuLink();
    connect(back, &QPushButton::clicked, this, [this] { saveNow(); go(0); });
    v->addWidget(back, 0, Qt::AlignLeft);
    v->addWidget(pageTitle(QStringLiteral("Config")));
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->viewport()->setAutoFillBackground(false);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* inner = new QWidget;
    auto* iv = new QVBoxLayout(inner);
    iv->setContentsMargins(0, 0, 0, 0);
    iv->setSpacing(12);
    auto add = [&](QVBoxLayout* box, const QString& text, const QString& tip, bool on) {
        auto* c = new QCheckBox(text);
        c->setToolTip(tip);
        c->setChecked(on);
        box->addWidget(c);
        connect(c, &QCheckBox::toggled, this, [this] { saveNow(); });
        return c;
    };
    auto* game = card(QStringLiteral("Game"));
    auto* gameBox = qobject_cast<QVBoxLayout*>(game->layout());
    display_ = add(gameBox, QStringLiteral("Game screen"), QStringLiteral("Show the game in its own window"), settings_.display);
    splash_ = add(gameBox, QStringLiteral("Splash screen"), QStringLiteral("Powered by UnSpike, then fades into the game"), settings_.splash);
    hwvideo_ = add(gameBox, QStringLiteral("Hardware video decoding"),
                  QStringLiteral("Game videos decoded by the graphics card's driver, through FFmpeg. Off: FFmpeg on the CPU"),
                  settings_.hwvideo);
    hz_ = add(gameBox, QStringLiteral("50 Hz mains"), QStringLiteral("Off: a 60 Hz cabinet (North America)"), settings_.hz50);
    const bool azaharHere = QFileInfo::exists(QDir(root_).filePath(
#ifdef UNSPIKE_WINDOWS
        QStringLiteral("unspike-azahar.exe")
#else
        QStringLiteral("unspike-azahar")
#endif
        ));
    azahar_ = add(gameBox, QStringLiteral("Azahar CPU engine"),
                  azaharHere ? QStringLiteral("Azahar's dynarmic. Off: Vita3K's dynarmic")
                             : QStringLiteral("unspike-azahar is missing: Vita3K's dynarmic is used"),
                  settings_.azahar);
    auto* extraLabel = new QLabel(QStringLiteral("Extra environment"));
    extraLabel->setObjectName(QStringLiteral("muted"));
    gameBox->addWidget(extraLabel);
    extra_ = new QLineEdit(settings_.extra);
    extra_->setPlaceholderText(QStringLiteral("K=V K2=V2"));
    gameBox->addWidget(extra_);
    connect(extra_, &QLineEdit::editingFinished, this, [this] { saveNow(); });
    iv->addWidget(game);

    auto* cabinet = card(QStringLiteral("Cabinet"));
    auto* cabBox = qobject_cast<QVBoxLayout*>(cabinet->layout());
    verbose_ = add(cabBox, QStringLiteral("Verbose log"), QStringLiteral("More detail in the log (-v)"), settings_.verbose);
    strace_ = add(cabBox, QStringLiteral("Trace system calls"), QStringLiteral("strace in the log: very slow"), settings_.strace);
    perf_ = add(cabBox, QStringLiteral("Performance log"), QStringLiteral("logs/perf: frame times, CPU, memory (with Visual Pinball too)"), settings_.perf);
#ifdef UNSPIKE_WINDOWS
    dof_ = add(cabBox, QStringLiteral("Cabinet toys (DOF)"),
               QStringLiteral("UnSpike drives DOF from the machine: VPX 10.9's libdof, else DirectOutput. Off: the table's own"),
               settings_.dof);
    noGlass_ = add(cabBox, QStringLiteral("No backglass with DOF"),
                   QStringLiteral("Fallback only: B2S.Server stays off. Normally it keeps the backglass with its plugins off"),
                   settings_.noBackglass);
#endif
    auto* folders = new QHBoxLayout;
    auto* rootBtn = new QPushButton(QStringLiteral("UnSpike"));
    auto* romsBtn = new QPushButton(QStringLiteral("roms"));
    auto* logsBtn = new QPushButton(QStringLiteral("logs"));
    auto* keysBtn = new QPushButton(QStringLiteral("Cabinet keys"));
    folders->addWidget(rootBtn);
    folders->addWidget(romsBtn);
    folders->addWidget(logsBtn);
    folders->addWidget(keysBtn);
    cabBox->addLayout(folders);
    connect(rootBtn, &QPushButton::clicked, this, [this] { openPath(root_); });
    connect(romsBtn, &QPushButton::clicked, this, [this] { openPath(QDir(root_).filePath(QStringLiteral("roms"))); });
    connect(logsBtn, &QPushButton::clicked, this, [this] { openPath(QDir(root_).filePath(QStringLiteral("logs"))); });
    connect(keysBtn, &QPushButton::clicked, this, [this] { go(5); });
#ifdef UNSPIKE_HAS_PATCHER
    auto* prep = new QPushButton(QStringLiteral("Prepare table"));
    auto* vpx = new QPushButton(QStringLiteral("vpx"));
    auto* row = new QHBoxLayout;
    row->addWidget(prep);
    row->addWidget(vpx);
    cabBox->addLayout(row);
    connect(vpx, &QPushButton::clicked, this, [this] { openPath(QDir(root_).filePath(QStringLiteral("vpx"))); });
    connect(prep, &QPushButton::clicked, this, [this] {
        const QString src = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"), QStringLiteral("The table you downloaded (it is only read)"),
                                     QStringLiteral("vpx_source_dir"));
        if (src.isEmpty()) return;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const PrepOut r = prepareOne(root_, src, {}, {}, {});
        QApplication::restoreOverrideCursor();
        fillTables();
        QMessageBox::information(this, QStringLiteral("UnSpike"), r.ok ? QStringLiteral("Prepared: %1").arg(r.dst) : r.err);
    });
#endif
    iv->addWidget(cabinet);
    iv->addStretch(1);
    scroll->setWidget(inner);
    v->addWidget(scroll, 1);
    stack_->addWidget(w);
}

void MainWindow::buildKeys() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    auto* back = menuLink();
    connect(back, &QPushButton::clicked, this, [this] { go(0); });
    v->addWidget(back, 0, Qt::AlignLeft);
    v->addWidget(pageTitle(QStringLiteral("Cabinet keys")));
    keysView_ = new QTableWidget(kKeyCount, 2);
    keysView_->setHorizontalHeaderLabels({QStringLiteral("Button"), QStringLiteral("Key")});
    keysView_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    polishList(keysView_, false);
    for (int i = 0; i < kKeyCount; ++i) {
        keysView_->setItem(i, 0, new QTableWidgetItem(QString::fromUtf8(kKeys[i].label)));
        keysView_->setItem(i, 1, new QTableWidgetItem(keyName(keys_[i])));
    }
    v->addWidget(keysView_, 1);
    auto* row = new QHBoxLayout;
    auto* change = new QPushButton(QStringLiteral("Change"));
    auto* none = new QPushButton(QStringLiteral("No key"));
    auto* reset = new QPushButton(QStringLiteral("Reset"));
    setPrimary(change, true);
    row->addWidget(change);
    row->addWidget(none);
    row->addWidget(reset);
    v->addLayout(row);
    auto apply = [this](int i, unsigned vk) {
        keys_[i] = vk;
        keysView_->item(i, 1)->setText(keyName(vk));
        saveKeys(root_, keys_);
    };
    connect(change, &QPushButton::clicked, this, [this, apply] {
        const int i = keysView_->currentRow();
        if (i < 0) return;
        KeyGrab grab(this);
        if (grab.exec() == QDialog::Accepted && grab.got) apply(i, grab.vk);
    });
    connect(none, &QPushButton::clicked, this, [this, apply] {
        const int i = keysView_->currentRow();
        if (i >= 0) apply(i, 0);
    });
    connect(reset, &QPushButton::clicked, this, [this, apply] {
        for (int i = 0; i < kKeyCount; ++i) apply(i, kKeys[i].vk);
    });
    stack_->addWidget(w);
}

void MainWindow::buildAbout() {
    auto* w = pageShell();
    auto* v = pageLayout(w);
    auto* back = menuLink();
    connect(back, &QPushButton::clicked, this, [this] { go(0); });
    v->addWidget(back, 0, Qt::AlignLeft);
    v->addWidget(pageTitle(QStringLiteral("About")));
    auto* text = new QPlainTextEdit;
    text->setReadOnly(true);
    text->setPlainText(QString::fromUtf8(UNSPIKE_NAME) +
                       QStringLiteral(
                           "\nStern SPIKE 2 runtime for Windows\n\n"
                           "UnSpike runs the software of a SPIKE 2 SD card on a 64-bit Windows 10/11 PC, "
                           "without a virtual machine and without WSL. Everything it needs and everything it "
                           "stores stays in its own folder. This window is Qt 6, so it also opens on Linux and "
                           "macOS; starting a game needs the Windows engine.\n\n"
                           "How it works\n"
                           "• CPU: the card's ARM code runs on dynarmic (0BSD), a JIT recompiler.\n"
                           "• System: the game's Linux system calls are translated to Win32.\n"
                           "• Files: the card image is read in place (ext4 and FAT), never modified; each "
                           "machine's NVRAM is kept in nvram/<game>/.\n"
                           "• Graphics: the game's OpenGL ES is replayed on ANGLE (BSD) over Direct3D 11.\n"
                           "• Video and sound: the game's H.264 clips are decoded by FFmpeg; sound is played through WASAPI.\n\n"
                           "Credits\n"
                           "• Guest libraries (runtime/guest): from spike2-vpx, MIT, (c) A. J. Bergh, "
                           "after D. Vanderburgh's pinball-asset-decryptor (MIT).\n"
                           "• Visual Pinball connector (unspike-vpx.dll, Prepare table): a port of spike2-vpx's "
                           "controller, table patchers and table maps (MIT, (c) D. Vanderburgh, A. J. Bergh).\n"
                           "• dynarmic and its dependencies (fmt, mcl, robin-map, xbyak, zycore, zydis).\n"
                           "• ANGLE, the Almost Native Graphics Layer Engine.\n"
                           "• Qt 6, the window of this launcher (LGPL).\n"
                           "The licences are in the licenses folder.\n\n"
                           "UnSpike contains no Stern Pinball code or data. Use only images of SD cards you own. "
                           "Stern and SPIKE are trademarks of Stern Pinball, Inc.; UnSpike is not affiliated "
                           "with or endorsed by Stern Pinball.\n"));
    v->addWidget(text, 1);
    auto* lic = new QPushButton(QStringLiteral("Licenses"));
    connect(lic, &QPushButton::clicked, this, [this] { openPath(QDir(root_).filePath(QStringLiteral("licenses"))); });
    v->addWidget(lic);
    stack_->addWidget(w);
}

void MainWindow::go(int page) {
    if (page == 2) wizGo(0);
    if (page == 3) fillTables();
    stack_->setCurrentIndex(page);
    refreshMenu();
}

void MainWindow::refreshMenu() {
    int ok = 0;
    {
        std::lock_guard lock(romMu_);
        for (const auto& r : roms_) ok += r.state == RomRow::Ok;
    }
    if (testBlurb_) {
        if (scanning_ && !ok) testBlurb_->setText(QStringLiteral("Looking for card images..."));
        else if (!ok) testBlurb_->setText(QStringLiteral("No card image in roms yet"));
        else testBlurb_->setText(QStringLiteral("%1 card image%2 ready").arg(ok).arg(ok == 1 ? QString() : QStringLiteral("s")));
    }
    if (testInfo_) testInfo_->setText(testBlurb_ ? testBlurb_->text() : QString());
#ifdef UNSPIKE_HAS_PATCHER
    if (tablesBlurb_) tablesBlurb_->setText(tables_.isEmpty() && !QFileInfo::exists(QDir(root_).filePath(QStringLiteral("vpx")))
                                                ? QStringLiteral("Visual Pinball tables and their patch")
                                                : tablesBlurb(tables_));
#else
    if (tablesBlurb_) tablesBlurb_->setText(QStringLiteral("Visual Pinball tables and their patch"));
#endif
}

void MainWindow::refreshRoms() {
    setPrimary(romAll_, romShow_ == 0);
    setPrimary(romHave_, romShow_ == 1);
    setPrimary(romNeed_, romShow_ == 2);
    romAll_->setChecked(romShow_ == 0);
    romHave_->setChecked(romShow_ == 1);
    romNeed_->setChecked(romShow_ == 2);
    QString keep;
    if (romsView_->currentRow() >= 0) {
        const int i = romsView_->item(romsView_->currentRow(), 0)->data(Qt::UserRole).toInt();
        std::lock_guard lock(romMu_);
        if (i >= 0 && i < roms_.size()) keep = roms_[i].path.isEmpty() ? QStringLiteral("?") + roms_[i].name : roms_[i].path;
    }
    if (keep.isEmpty()) keep = settings_.last;
    struct Row { int index; QString name, status; };
    QVector<Row> show;
    {
        std::lock_guard lock(romMu_);
        for (int i = 0; i < roms_.size(); ++i) {
            const RomRow& r = roms_[i];
            if (romShow_ == 1 && r.state != RomRow::Ok) continue;
            if (romShow_ == 2 && r.state != RomRow::Missing) continue;
            QString name = r.name;
            if (r.card >= 0 && r.card < cat_.cards.size()) name = cat_.cards[r.card].title;
            show.push_back({i, name, statusText(r)});
        }
    }
    const bool same = romsView_->rowCount() == show.size();
    if (same) {
        for (int i = 0; i < show.size(); ++i) {
            if (romsView_->item(i, 0)->data(Qt::UserRole).toInt() != show[i].index) {
                romsView_->setRowCount(0);
                break;
            }
            romsView_->item(i, 0)->setText(show[i].name);
            romsView_->item(i, 1)->setText(show[i].status);
        }
    }
    if (romsView_->rowCount() != show.size()) {
        romsView_->setRowCount(show.size());
        int select = 0;
        for (int i = 0; i < show.size(); ++i) {
            auto* name = new QTableWidgetItem(show[i].name);
            name->setData(Qt::UserRole, show[i].index);
            romsView_->setItem(i, 0, name);
            romsView_->setItem(i, 1, new QTableWidgetItem(show[i].status));
            QString key;
            std::lock_guard lock(romMu_);
            const RomRow& r = roms_[show[i].index];
            key = r.path.isEmpty() ? QStringLiteral("?") + r.name : r.path;
            if (key == keep) select = i;
        }
        if (!show.isEmpty()) romsView_->selectRow(select);
    }
    refreshMenu();
    updateRunButtons();
}

void MainWindow::refreshStatus() {
    QString st = scanning_ ? QStringLiteral("Scanning the roms folder...") : QStringLiteral("Ready");
    int sel = -1;
    if (romsView_->currentRow() >= 0) sel = romsView_->item(romsView_->currentRow(), 0)->data(Qt::UserRole).toInt();
    RomRow cur;
    bool have = false;
    {
        std::lock_guard lock(romMu_);
        if (sel >= 0 && sel < roms_.size()) {
            cur = roms_[sel];
            have = true;
        }
    }
    if (engine_->state() != QProcess::NotRunning) {
        const qint64 sec = (QDateTime::currentMSecsSinceEpoch() - started_) / 1000;
        st = QStringLiteral("%1 running, %2 s").arg(runningTitle_).arg(sec);
        if (watch_.attractMs >= 0) st += QStringLiteral("  ·  attract at %1 s").arg(watch_.attractMs / 1000.0, 0, 'f', 1);
        else st += QStringLiteral("  ·  booting");
        if (watch_.fps() >= 0) st += QStringLiteral("  ·  %1 fps").arg(watch_.fps(), 0, 'f', 1);
    } else if (have && cur.state == RomRow::Missing) {
        st = QStringLiteral("Not in roms: copy this card's image there, then Rescan.");
    } else if (have && cur.state == RomRow::BadHash) {
        st = QStringLiteral("MD5 mismatch: a modified card, or a version UnSpike does not know.");
    } else if (have && cur.state == RomRow::Ok && cur.backup) {
        st = QStringLiteral("The compressed image is missing. Restore puts the original name back.");
    } else if (have && cur.state == RomRow::Ok && cur.compact) {
        st = QStringLiteral("Ready: compressed image. The original is kept beside it.");
    } else if (have && cur.state == RomRow::Ok) {
        st = QStringLiteral("Ready: Start, or double-click the game. Compress keeps the original as .original.");
    }
    if (!watch_.fatal.isEmpty()) st += QStringLiteral("\n") + watch_.fatal.left(160);
    if (!engineOk_) st = QStringLiteral("Start is off: this system has no UnSpike engine.");
    status_->setText(st);
}

void MainWindow::updateRunButtons() {
    int sel = -1;
    if (romsView_ && romsView_->currentRow() >= 0) sel = romsView_->item(romsView_->currentRow(), 0)->data(Qt::UserRole).toInt();
    bool ok = false, backup = false, compact = false;
    {
        std::lock_guard lock(romMu_);
        if (sel >= 0 && sel < roms_.size() && roms_[sel].state == RomRow::Ok) {
            ok = true;
            backup = roms_[sel].backup;
            compact = roms_[sel].compact;
        }
    }
    const bool running = engine_->state() != QProcess::NotRunning;
    startBtn_->setEnabled(engineOk_ && ok && !running && !busy_);
    stopBtn_->setEnabled(running);
    if (compressBtn_) {
        compressBtn_->setText(backup ? QStringLiteral("Restore") : QStringLiteral("Compress"));
        compressBtn_->setEnabled(ok && !running && !busy_ && !scanning_ && !compact);
    }
}

void MainWindow::rescan() {
    if (busy_) return;
    if (scan_.joinable()) {
        scanCancel_ = true;
        scan_.join();
    }
    scanCancel_ = false;
    scanning_ = true;
    scan_ = std::thread([this] { scanWorker(); });
}

void MainWindow::scanWorker() {
    QVector<RomRow> found;
    QStringList stamps;
    QVector<QString> idPaths;
    QVector<quint64> idSizes;
    const QDir romsDir(QDir(root_).filePath(QStringLiteral("roms")));
    QVector<QFileInfo> files;
    for (const QFileInfo& info : romsDir.entryInfoList(QDir::Files)) {
        if (scanCancel_) return;
        const QString name = info.fileName();
        if (name.startsWith(QLatin1Char('.'))) continue;
        if (name.endsWith(QLatin1String(".part"), Qt::CaseInsensitive)) continue;
        files.push_back(info);
    }
    auto hasName = [&](const QString& name) {
        for (const QFileInfo& f : files)
            if (f.fileName().compare(name, Qt::CaseInsensitive) == 0) return true;
        return false;
    };
    for (const QFileInfo& info : files) {
        if (scanCancel_) return;
        const QString name = info.fileName();
        const bool backup = unspike::rom::isBackupName(name);
        if (backup && hasName(name.left(name.size() - 9))) continue;
        QString idPath = info.absoluteFilePath();
        quint64 idSize = quint64(info.size());
        bool compact = false;
        if (!backup && hasName(name + QStringLiteral(".original"))) {
            compact = true;
            idPath = unspike::rom::backupSibling(info.absoluteFilePath());
            idSize = quint64(QFileInfo(idPath).size());
        }
        RomRow r;
        r.name = name;
        r.path = info.absoluteFilePath();
        r.size = quint64(info.size());
        r.compact = compact;
        r.backup = backup;
        r.state = RomRow::Unknown;
        for (int i = 0; i < cat_.cards.size(); ++i)
            if (cat_.cards[i].size == idSize) {
                r.state = RomRow::Hashing;
                r.card = i;
                break;
            }
        stamps.push_back(romStamp(idPath, idSize));
        idPaths.push_back(idPath);
        idSizes.push_back(idSize);
        found.push_back(r);
    }
    {
        std::lock_guard lock(romMu_);
        roms_ = found;
    }
    QMetaObject::invokeMethod(this, [this] { refreshRoms(); }, Qt::QueuedConnection);
    Ini cache(QDir(root_).filePath(QStringLiteral("config/romcache.ini")));
    for (int pass = 0; pass < 2 && !scanCancel_; ++pass) {
        for (int row = 0; row < found.size() && !scanCancel_; ++row) {
            if (found[row].state != RomRow::Hashing) continue;
            const QString idName = QFileInfo(idPaths[row]).fileName();
            const QString cached = cache.get(QStringLiteral("md5"), idName);
            QString md5;
            if (cached.startsWith(stamps[row] + QLatin1Char('|'))) md5 = cached.mid(stamps[row].size() + 1);
            if (md5.isEmpty() && pass == 0) continue;
            if (pass == 1 && !md5.isEmpty()) continue;
            if (md5.isEmpty()) {
                QFile file(idPaths[row]);
                if (!file.open(QIODevice::ReadOnly)) continue;
                QCryptographicHash hash(QCryptographicHash::Md5);
                quint64 done = 0;
                while (!file.atEnd() && !scanCancel_) {
                    const QByteArray chunk = file.read(8 << 20);
                    if (chunk.isEmpty()) break;
                    hash.addData(chunk);
                    done += quint64(chunk.size());
                    std::lock_guard lock(romMu_);
                    if (row < roms_.size()) roms_[row].pct = idSizes[row] ? int(done * 100 / idSizes[row]) : 0;
                }
                if (scanCancel_ || done != idSizes[row]) continue;
                md5 = QString::fromLatin1(hash.result().toHex());
                cache.set(QStringLiteral("md5"), idName, stamps[row] + QLatin1Char('|') + md5);
                cache.save();
            }
            int match = -1;
            for (int i = 0; i < cat_.cards.size(); ++i)
                if (cat_.cards[i].size == idSizes[row] && cat_.cards[i].md5.compare(md5, Qt::CaseInsensitive) == 0) match = i;
            found[row].state = match >= 0 ? RomRow::Ok : RomRow::BadHash;
            if (match >= 0) found[row].card = match;
            std::lock_guard lock(romMu_);
            if (row < roms_.size()) roms_[row] = found[row];
        }
    }
    if (scanCancel_) {
        scanning_ = false;
        QMetaObject::invokeMethod(this, [this] { refreshRoms(); }, Qt::QueuedConnection);
        return;
    }
    {
        std::lock_guard lock(romMu_);
        roms_ = found;
        for (int i = 0; i < cat_.cards.size(); ++i) {
            bool have = false;
            for (const auto& r : roms_) have |= r.state == RomRow::Ok && r.card == i;
            if (!have) {
                RomRow r;
                r.name = cat_.cards[i].file;
                r.size = cat_.cards[i].size;
                r.state = RomRow::Missing;
                r.card = i;
                roms_.push_back(r);
            }
        }
        std::sort(roms_.begin(), roms_.end(), [&](const RomRow& a, const RomRow& b) {
            const QString na = a.card >= 0 ? cat_.cards[a.card].title : a.name;
            const QString nb = b.card >= 0 ? cat_.cards[b.card].title : b.name;
            const QString ka = sortKey(na), kb = sortKey(nb);
            return ka != kb ? ka < kb : na < nb;
        });
        scanning_ = false;
    }
    QMetaObject::invokeMethod(this, [this] { refreshRoms(); }, Qt::QueuedConnection);
}

void MainWindow::compressSelected() {
    if (busy_ || scanning_ || !compressBtn_ || !compressBtn_->isEnabled()) return;
    const int sel = romsView_->currentRow();
    if (sel < 0) return;
    const int index = romsView_->item(sel, 0)->data(Qt::UserRole).toInt();
    RomRow rom;
    {
        std::lock_guard lock(romMu_);
        if (index < 0 || index >= roms_.size() || roms_[index].state != RomRow::Ok) return;
        rom = roms_[index];
    }
    if (rom.backup) {
        QString err;
        if (!unspike::rom::restoreOriginal(rom.path, err))
            QMessageBox::warning(this, QStringLiteral("UnSpike"), err);
        rescan();
        return;
    }
    if (rom.compact || rom.card < 0 || rom.card >= cat_.cards.size()) return;
    if (job_.joinable()) job_.join();
    const Card card = cat_.cards[rom.card];
    jobCancel_.store(false);
    busy_ = true;
    updateRunButtons();

    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Compress card"));
    dlg.setMinimumSize(480, 460);
    auto* lay = new QVBoxLayout(&dlg);
    auto* title = new QLabel(QStringLiteral("Checking the card"));
    title->setObjectName(QStringLiteral("cardTitle"));
    title->setWordWrap(true);
    lay->addWidget(title);
    const QStringList steps = {QStringLiteral("Checking the card"),
                               QStringLiteral("Reading the partitions"),
                               QStringLiteral("Renaming the original"),
                               QStringLiteral("Writing the compact image"),
                               QStringLiteral("Checking the compact image"),
                               QStringLiteral("Card compressed")};
    std::array<QLabel*, 6> labels{};
    for (int i = 0; i < 6; i++) {
        labels[size_t(i)] = new QLabel(QStringLiteral("         ") + steps[i]);
        labels[size_t(i)]->setObjectName(QStringLiteral("muted"));
        lay->addWidget(labels[size_t(i)]);
    }
    auto* bar = new QProgressBar;
    bar->setRange(0, 0);
    bar->setTextVisible(false);
    lay->addWidget(bar);
    auto* log = new QPlainTextEdit;
    log->setReadOnly(true);
    log->setMinimumHeight(160);
    lay->addWidget(log, 1);
    auto* cancelBtn = new QPushButton(QStringLiteral("Cancel"));
    lay->addWidget(cancelBtn, 0, Qt::AlignRight);

    struct Outcome {
        bool ok = false;
        bool finished = false;
        QString err;
    };
    auto* out = new Outcome;
    const QString path = rom.path;
    const QString md5 = card.md5;
    const quint64 size = card.size;
    job_ = std::thread([this, path, md5, size, out, title, labels, steps, bar, log, cancelBtn] {
        const auto report = [=](unspike::rom::SlimPhase ph, quint64 done, quint64 total, const QString& note) {
            QMetaObject::invokeMethod(this, [=] {
                if (!title) return;
                const int idx = int(ph);
                if (idx >= 0 && idx < steps.size()) title->setText(steps[idx]);
                for (int i = 0; i < 6; i++) {
                    const QString mark = i < idx ? QStringLiteral("  done   ") : i == idx ? QStringLiteral("  now    ") : QStringLiteral("         ");
                    labels[size_t(i)]->setText(mark + steps[i]);
                }
                if (total) {
                    bar->setRange(0, 1000);
                    bar->setValue(int(std::min(done, total) * 1000 / total));
                }
                if (!note.isEmpty()) log->appendPlainText(note);
            }, Qt::QueuedConnection);
        };
        QString err;
        quint64 before = 0, after = 0;
        const bool ok = unspike::rom::slimCard(path, md5, size, jobCancel_, report, before, after, err);
        Q_UNUSED(before);
        Q_UNUSED(after);
        out->ok = ok;
        out->err = err;
        QMetaObject::invokeMethod(this, [=] {
            out->finished = true;
            bar->setRange(0, 1);
            bar->setValue(ok ? 1 : 0);
            if (!ok) {
                title->setText(QStringLiteral("Could not compress the card"));
                if (!err.isEmpty()) log->appendPlainText(err);
            }
            cancelBtn->setText(QStringLiteral("Close"));
            cancelBtn->setEnabled(true);
        }, Qt::QueuedConnection);
    });
    connect(cancelBtn, &QPushButton::clicked, &dlg, [this, &dlg, cancelBtn, out] {
        if (out->finished) dlg.accept();
        else {
            jobCancel_.store(true);
            cancelBtn->setEnabled(false);
            cancelBtn->setText(QStringLiteral("Cancelling..."));
        }
    });
    dlg.exec();
    jobCancel_.store(true);
    if (job_.joinable()) job_.join();
    QApplication::processEvents();
    delete out;
    busy_ = false;
    rescan();
}

void MainWindow::startGame() {
    if (busy_ || !engineOk_ || engine_->state() != QProcess::NotRunning) return;
    int sel = romsView_->currentRow();
    if (sel < 0) return;
    const int i = romsView_->item(sel, 0)->data(Qt::UserRole).toInt();
    RomRow rom;
    {
        std::lock_guard lock(romMu_);
        if (i < 0 || i >= roms_.size() || roms_[i].state != RomRow::Ok) return;
        rom = roms_[i];
    }
    if (!QFileInfo::exists(QDir(root_).filePath(QStringLiteral("runtime/guest/lib/hwshim.so")))) {
        log_->appendPlainText(QStringLiteral("runtime/guest/lib/hwshim.so is missing: the UnSpike folder is incomplete."));
        return;
    }
    saveNow();
    const Card& card = cat_.cards[rom.card];
    settings_.last = rom.path;
    saveSettings(root_, settings_);
    QDir().mkpath(QDir(root_).filePath(QStringLiteral("nvram")));
    QDir().mkpath(QDir(root_).filePath(QStringLiteral("tmp")));
    QDir().mkpath(QDir(root_).filePath(QStringLiteral("logs")));
    writeNodes(root_, card);
    QString note;
    const QString cmd = buildCommand(root_, settings_, cat_, card, rom, keys_, false, &note);
    if (!note.isEmpty()) log_->appendPlainText(note.trimmed());
    engine_->setWorkingDirectory(root_);
#ifdef UNSPIKE_WINDOWS
    platform::hideEngineConsole(*engine_);
#endif
    watch_.reset();
    engine_->startCommand(cmd);
    if (!engine_->waitForStarted(15000)) {
        log_->appendPlainText(QStringLiteral("Cannot start the engine."));
        return;
    }
#ifdef UNSPIKE_WINDOWS
    platform::assignKillOnClose(engine_->processId());
#endif
    logFile_.setFileName(QDir(root_).filePath(QStringLiteral("logs/%1.log").arg(card.id)));
    logFile_.open(QIODevice::WriteOnly | QIODevice::Truncate);
    if (logFile_.isOpen()) logFile_.write("> " + cmd.toUtf8() + "\n");
    runningTitle_ = card.title;
    started_ = QDateTime::currentMSecsSinceEpoch();
    log_->appendPlainText(QStringLiteral("> ") + cmd);
    updateRunButtons();
    refreshStatus();
}

void MainWindow::stopGame() {
    if (engine_->state() != QProcess::NotRunning) engine_->kill();
}

void MainWindow::readEngine() {
    const QByteArray chunk = engine_->readAll();
    if (logFile_.isOpen()) {
        logFile_.write(chunk);
        logFile_.flush();
    }
    const QString shown = watch_.take(chunk, filter_->text());
    if (!shown.isEmpty()) log_->appendPlainText(shown.trimmed());
}

void MainWindow::engineFinished(int code) {
    readEngine();
    if (logFile_.isOpen()) {
        logFile_.write(QStringLiteral("\n[unspike-launcher] unspike exited, code %1 (0x%2)\n").arg(code).arg(uint(code), 0, 16).toUtf8());
        logFile_.close();
    }
    log_->appendPlainText(QStringLiteral("[unspike-launcher] unspike exited, code %1 (0x%2)").arg(code).arg(uint(code), 0, 16));
    updateRunButtons();
    refreshStatus();
}

void MainWindow::saveNow() {
    if (!display_) return;
    settings_.display = display_->isChecked();
    settings_.splash = splash_->isChecked();
    settings_.verbose = verbose_->isChecked();
    settings_.strace = strace_->isChecked();
    settings_.perf = perf_->isChecked();
    settings_.hwvideo = hwvideo_->isChecked();
    settings_.hz50 = hz_->isChecked();
    settings_.azahar = azahar_->isChecked();
    settings_.extra = extra_->text();
#ifdef UNSPIKE_WINDOWS
    if (dof_) settings_.dof = dof_->isChecked();
    if (noGlass_) settings_.noBackglass = noGlass_->isChecked();
#endif
    int sel = romsView_ && romsView_->currentRow() >= 0 ? romsView_->item(romsView_->currentRow(), 0)->data(Qt::UserRole).toInt() : -1;
    {
        std::lock_guard lock(romMu_);
        if (sel >= 0 && sel < roms_.size()) settings_.last = roms_[sel].path.isEmpty() ? QStringLiteral("?") + roms_[sel].name : roms_[sel].path;
    }
    saveSettings(root_, settings_);
    engineOk_ = enginePresent(root_, settings_);
    updateRunButtons();
}

void MainWindow::openPath(const QString& path) {
    QDir().mkpath(path);
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void MainWindow::remember(const QString& key, const QString& file) {
    Ini ini(QDir(root_).filePath(QStringLiteral("config/launcher.ini")));
    ini.set(QStringLiteral("launcher"), key, QFileInfo(file).absolutePath());
    ini.save();
}

QString MainWindow::pickFile(const QString& filter, const QString& title, const QString& dirKey) {
    Ini ini(QDir(root_).filePath(QStringLiteral("config/launcher.ini")));
    QString dir = ini.get(QStringLiteral("launcher"), dirKey);
    if (dir.isEmpty()) dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const QString file = QFileDialog::getOpenFileName(this, title, dir, filter);
    if (!file.isEmpty()) remember(dirKey, file);
    return file;
}

bool MainWindow::romReady(int card, QString* path) const {
    std::lock_guard lock(romMu_);
    for (const auto& r : roms_)
        if (r.state == RomRow::Ok && r.card == card) {
            if (path) *path = r.path;
            return true;
        }
    return false;
}

void MainWindow::wzShowChanged(int which) {
    wizShow_ = which;
    setPrimary(wzAll_, which == 0);
    setPrimary(wzNeed_, which == 1);
    setPrimary(wzHave_, which == 2);
    wzAll_->setChecked(which == 0);
    wzNeed_->setChecked(which == 1);
    wzHave_->setChecked(which == 2);
    wizFill();
}

void MainWindow::wizFill() {
    const int keep = wizGames_->currentRow() >= 0 ? wizGames_->item(wizGames_->currentRow(), 0)->data(Qt::UserRole).toInt() : wizCard_;
    wizGames_->setRowCount(0);
    int select = 0, n = 0;
    for (int i = 0; i < cat_.wizard.size(); ++i) {
        const bool installed = romReady(cat_.wizard[i].card);
        if (wizShow_ == 1 && installed) continue;
        if (wizShow_ == 2 && !installed) continue;
        wizGames_->insertRow(n);
        const Card& c = cat_.cards[cat_.wizard[i].card];
        auto* name = new QTableWidgetItem(c.title);
        name->setData(Qt::UserRole, cat_.wizard[i].card);
        wizGames_->setItem(n, 0, name);
        const QString st = installed ? QStringLiteral("ready") : cat_.wizard[i].tables.isEmpty() ? QStringLiteral("no table") : QString();
        wizGames_->setItem(n, 1, new QTableWidgetItem(st));
        if (cat_.wizard[i].card == keep) select = n;
        ++n;
    }
    if (n) wizGames_->selectRow(select);
    wzNext_->setEnabled(n > 0 && wizGames_->currentRow() >= 0);
}

void MainWindow::wizGo(int step) {
    wizStep_ = step;
    wizBar_->setVisible(step == 1 || step == 2);
    wizBar_->setRange(0, 1);
    wizBar_->setValue(0);
    wizReport_->setVisible(step != 0);
    wizPath_->setVisible(step == 3);
    wzOpen_->setVisible(step == 3);
    wzCopy_->setVisible(step == 3);
    wizGameRow_->setVisible(step == 0);
    wizGames_->setVisible(step == 0);
    wizTableBox_->setVisible(false);
    wzLink_->setVisible(step == 1 || step == 2);
    wzPick_->setVisible(step == 1 || step == 2);
    wzPickImg_->setVisible(step == 1);
    wzPrev_->setVisible(step != 0 && !busy_);
    wzNext_->setVisible(!busy_);
    wzCancel_->setVisible(busy_);
    wzNext_->setText(step == 3 ? QStringLiteral("Finish") : QStringLiteral("Next"));
    wzPick_->setText(step == 2 ? QStringLiteral("Choose the downloaded .vpx...") : QStringLiteral("Extract a .zip"));
    if (step == 0) {
        wizTitle_->setText(QStringLiteral("Which game?"));
        wizBody_->setText(QStringLiteral("The games UnSpike runs. You need the game's card image (from its download page or your own SD card) "
                                         "and, to play it in Visual Pinball, one of its tables."));
        wizFill();
        return;
    }
    if (wizCard_ < 0 || wizCard_ >= cat_.cards.size()) return;
    const Card& c = cat_.cards[wizCard_];
    const WizCard& w = cat_.wizard[wizCard_];
    if (step == 1) {
        wizTitle_->setText(c.title);
        wizRomOk_ = romReady(wizCard_, &wizRomPath_);
        wizReport_->clear();
        if (wizRomOk_) {
            wizBody_->setText(QStringLiteral("This card image is already in roms and checked: nothing to do. Next."));
            wizReport_->appendPlainText(QStringLiteral("Already in roms: ") + wizRomPath_);
            wzLink_->setVisible(false);
            wzPick_->setVisible(false);
            wzPickImg_->setVisible(false);
        } else {
            wizBody_->setText(QStringLiteral("1. On %1, download %2 (%3 unpacked).\n2. Extract that .zip into roms, or copy an image you already have (.raw / .img). Either way it is checked.")
                                  .arg(w.romUrl.isEmpty() ? QStringLiteral("the card's download page") : QStringLiteral("Stern's page"), w.romZip, gb(c.size)));
            wizReport_->appendPlainText(QStringLiteral("File to download (%1):").arg(c.title));
            wizReport_->appendPlainText(QStringLiteral("  ") + w.romZip);
        }
        wzLink_->setEnabled(!w.romUrl.isEmpty());
        wzNext_->setEnabled(wizRomOk_);
    } else if (step == 2) {
        wizTitle_->setText(QStringLiteral("Its Visual Pinball table"));
        wizTables_->blockSignals(true);
        wizTables_->clear();
        wizTableOk_ = false;
        wizVpxPath_.clear();
        for (int i = 0; i < w.tables.size(); ++i) {
            const TableOpt& t = w.tables[i];
            wizTables_->addItem(t.name + (t.by.isEmpty() ? QString() : QStringLiteral("  ·  ") + t.by));
            const QString out = QDir(root_).filePath(QStringLiteral("vpx/") + t.output);
            if (!wizTableOk_ && !t.output.isEmpty() && QFileInfo::exists(out)) {
                wizTableOk_ = true;
                wizVpxPath_ = out;
                wizTable_ = i;
            }
        }
        if (!w.tables.isEmpty()) wizTables_->setCurrentIndex(std::clamp(wizTable_, 0, int(w.tables.size()) - 1));
        wizTables_->blockSignals(false);
        wizTableBox_->setVisible(w.tables.size() > 1);
        if (w.tables.isEmpty()) {
            wizBody_->setText(QStringLiteral("No Visual Pinball table is wired to this game yet: it plays from Test, in its own window."));
            wzLink_->setVisible(false);
            wzPick_->setVisible(false);
        } else {
#ifndef UNSPIKE_HAS_PATCHER
            wizBody_->setText(QStringLiteral("Preparing a table is part of the Windows build. You can still install the card image and start the game where the engine exists."));
            wzPick_->setEnabled(false);
#else
            const TableOpt& t = w.tables[std::clamp(wizTable_, 0, int(w.tables.size()) - 1)];
            if (wizTableOk_) {
                const QString behind = patchBehind(root_, t);
                wizBody_->setText(behind.isEmpty() ? QStringLiteral("Already prepared: %1\nNext, or choose the .vpx to prepare it again.").arg(wizVpxPath_)
                                                   : QStringLiteral("Already prepared, but %1.\nChoose the .vpx to prepare it again, or Next.").arg(behind));
            } else if (t.buildsOn) {
                wizBody_->setText(QStringLiteral("1. Download %1 (the link).\n2. Download %2, the table it is made on.\n3. Choose the author's .vpx, then the original.")
                                      .arg(t.describe, t.fromDescribe));
            } else {
                wizBody_->setText(QStringLiteral("1. Download %1.\n2. Choose the .vpx: it is only read; the prepared copy goes in vpx.").arg(t.describe));
            }
            wzNext_->setText(wizTableOk_ ? QStringLiteral("Next") : QStringLiteral("Skip"));
#endif
        }
        wzNext_->setEnabled(true);
    } else {
        wzNext_->setText(QStringLiteral("Finish"));
        wzNext_->setEnabled(true);
        if (!wizVpxPath_.isEmpty()) {
            wizTitle_->setText(QStringLiteral("Ready to play"));
            wizBody_->setText(QStringLiteral("Open this table with Visual Pinball X (64-bit): the game starts in UnSpike with it, its screen in a window of its own."));
            wizPath_->setText(wizVpxPath_);
        } else {
            wizTitle_->setText(QStringLiteral("The card image is ready"));
            wizBody_->setText(QStringLiteral("No table was prepared. Start the game from Test (main menu); a table can be prepared later from here or from Config."));
            wizPath_->setText(wizRomPath_);
        }
        wizReport_->appendPlainText(QStringLiteral("Card image: ") + wizRomPath_);
        if (!wizVpxPath_.isEmpty()) wizReport_->appendPlainText(QStringLiteral("Prepared table: ") + wizVpxPath_);
    }
}

void MainWindow::wzPick(bool image) {
    if (busy_ || wizCard_ < 0) return;
    if (wizStep_ == 1) {
        const QString src = image ? pickFile(QStringLiteral("Card images (*.raw *.img);;All files (*)"), QStringLiteral("The card image to copy into roms"),
                                             QStringLiteral("rom_source_dir"))
                                  : pickFile(QStringLiteral("Zip archives (*.zip)"), QStringLiteral("The .zip you downloaded from Stern"),
                                             QStringLiteral("rom_source_dir"));
        if (src.isEmpty()) return;
        if (job_.joinable()) job_.join();
        jobCancel_ = false;
        busy_ = true;
        wizReport_->appendPlainText(QStringLiteral("Source: ") + src);
        job_ = std::thread([this, src] { wzWorkerRom(src); });
        wizGo(1);
        wzCancel_->setVisible(true);
        wzNext_->setVisible(false);
    } else if (wizStep_ == 2) {
#ifdef UNSPIKE_HAS_PATCHER
        const WizCard& w = cat_.wizard[wizCard_];
        if (w.tables.isEmpty()) return;
        const TableOpt& t = w.tables[std::clamp(wizTable_, 0, int(w.tables.size()) - 1)];
        QString src, base;
        QStringList only;
        if (t.buildsOn) {
            base = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"), QStringLiteral("The author's table you downloaded (it is only read)"),
                            QStringLiteral("vpx_source_dir"));
            if (base.isEmpty()) return;
            src = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"), QStringLiteral("The original it is made on (it is only read)"),
                           QStringLiteral("vpx_source_dir"));
            if (src.isEmpty()) return;
            only = {t.stem};
        } else {
            src = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"), QStringLiteral("The table you downloaded (it is only read)"),
                           QStringLiteral("vpx_source_dir"));
            if (src.isEmpty()) return;
            for (const TableOpt& one : w.tables)
                if (!one.buildsOn) only.push_back(one.stem);
        }
        if (job_.joinable()) job_.join();
        jobCancel_ = false;
        busy_ = true;
        wizReport_->appendPlainText(QStringLiteral("Source: ") + src);
        job_ = std::thread([this, src, only, base] { wzWorkerTable(src, only, base); });
        wzCancel_->setVisible(true);
        wzNext_->setVisible(false);
#else
        Q_UNUSED(image);
#endif
    }
}

void MainWindow::wzProgress(const QString& phase, quint64 done, quint64 total, const QString& line, bool finished, bool ok, const QString& err) {
    if (!phase.isEmpty()) wizTitle_->setText(phase);
    if (total) {
        wizBar_->setRange(0, 1000);
        wizBar_->setValue(int(done * 1000 / total));
    }
    if (!line.isEmpty()) wizReport_->appendPlainText(line);
    if (!finished) return;
    busy_ = false;
    wzCancel_->setVisible(false);
    wzNext_->setVisible(true);
    if (wizStep_ == 1) {
        wizRomOk_ = ok;
        if (ok) wizRomPath_ = err;
        else wizReport_->appendPlainText(err);
        wzNext_->setEnabled(ok);
        if (ok) rescan();
    } else if (wizStep_ == 2) {
        wizTableOk_ = ok;
        if (ok) {
            wizVpxPath_ = err;
            wzNext_->setText(QStringLiteral("Next"));
            fillTables();
        } else {
            wizReport_->appendPlainText(err);
        }
        wzNext_->setEnabled(true);
    }
}

void MainWindow::wzWorkerRom(QString src) {
    const Card& c = cat_.cards[wizCard_];
    unspike::rom::Card card{c.file, c.md5, c.size};
    auto report = [this](unspike::rom::Phase ph, quint64 done, quint64 total, const QString& note) {
        QString phase;
        switch (ph) {
        case unspike::rom::Phase::Archive: phase = QStringLiteral("Reading the archive's contents"); break;
        case unspike::rom::Phase::Space: phase = QStringLiteral("Checking the free space"); break;
        case unspike::rom::Phase::Extract: phase = QStringLiteral("Extracting the card image into roms"); break;
        case unspike::rom::Phase::Copy: phase = QStringLiteral("Copying the card image into roms"); break;
        case unspike::rom::Phase::Verify: phase = QStringLiteral("Verifying the image's MD5"); break;
        case unspike::rom::Phase::Done: phase = QStringLiteral("Card image installed"); break;
        }
        QString line;
        if (ph == unspike::rom::Phase::Done) line = QStringLiteral("Installed: ") + note;
        QMetaObject::invokeMethod(this, [this, phase, done, total, line] { wzProgress(phase, done, total, line, false, false, {}); },
                                  Qt::QueuedConnection);
    };
    QString dst, err;
    const bool ok = unspike::rom::importCard(src, QDir(root_).filePath(QStringLiteral("roms")), card, jobCancel_, report, dst, err);
    if (ok) {
        const QString stamp = romStamp(dst, c.size);
        Ini cache(QDir(root_).filePath(QStringLiteral("config/romcache.ini")));
        cache.set(QStringLiteral("md5"), QFileInfo(dst).fileName(), stamp + QLatin1Char('|') + c.md5);
        cache.save();
    }
    QMetaObject::invokeMethod(this, [this, ok, dst, err] { wzProgress({}, 0, 0, {}, true, ok, ok ? dst : err); }, Qt::QueuedConnection);
}

void MainWindow::wzWorkerTable(QString src, QStringList only, QString base) {
#ifdef UNSPIKE_HAS_PATCHER
    const PrepOut r = prepareOne(root_, src, only, base, [this](int step, int steps, const QString& what) {
        QMetaObject::invokeMethod(this, [this, step, steps, what] {
            wizBar_->setRange(0, steps);
            wizBar_->setValue(step);
            wzProgress(what, quint64(step), quint64(steps), what, false, false, {});
        }, Qt::QueuedConnection);
    });
    QMetaObject::invokeMethod(this, [this, r] { wzProgress({}, 0, 0, {}, true, r.ok, r.ok ? r.dst : r.err); }, Qt::QueuedConnection);
#else
    Q_UNUSED(src);
    Q_UNUSED(only);
    Q_UNUSED(base);
#endif
}

void MainWindow::fillTables() {
#ifdef UNSPIKE_HAS_PATCHER
    tables_ = scanTables(root_);
    if (!tablesView_) return;
    tablesView_->setRowCount(tables_.size());
    for (int i = 0; i < tables_.size(); ++i) {
        tablesView_->setItem(i, 0, new QTableWidgetItem(tables_[i].name));
        tablesView_->setItem(i, 1, new QTableWidgetItem(tables_[i].status));
    }
    refreshMenu();
#endif
}

void MainWindow::updateTables(bool all) {
#ifdef UNSPIKE_HAS_PATCHER
    if (tables_.isEmpty()) fillTables();
    QStringList log;
    const int sel = tablesView_ ? tablesView_->currentRow() : -1;
    for (int i = 0; i < tables_.size(); ++i) {
        if (tables_[i].current) continue;
        if (!all && i != sel) continue;
        TableRow r = tables_[i];
        if (r.system) {
            const bool ok = writeSystemScript(QDir(root_).filePath(QStringLiteral("vpx")));
            log.push_back(ok ? QStringLiteral("UnSpike.vbs written again") : QStringLiteral("UnSpike.vbs could not be written"));
            continue;
        }
        QString base = r.base;
        if (r.buildsOn && (base.isEmpty() || !QFileInfo::exists(base))) {
            base = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"), QStringLiteral("Where is the author's table? (it is only read)"),
                            QStringLiteral("vpx_source_dir"));
            if (base.isEmpty()) {
                log.push_back(r.name + QStringLiteral(": the author's table was not chosen"));
                continue;
            }
        }
        auto run = [&](const QString& src) {
            QApplication::setOverrideCursor(Qt::WaitCursor);
            const PrepOut out = prepareOne(root_, src, {r.stem}, base, {});
            QApplication::restoreOverrideCursor();
            return out;
        };
        PrepOut res;
        bool ask = true;
        if (!r.source.isEmpty() && QFileInfo::exists(r.source)) {
            res = run(r.source);
            if (!res.ok)
                ask = QMessageBox::question(this, QStringLiteral("UnSpike: Tables"),
                                            QStringLiteral("%1 could not be prepared again from\n%2\n\n%3\n\nChoose your copy of the table?")
                                                .arg(r.name, r.source, res.err)) == QMessageBox::Yes;
        }
        if (!res.ok && ask) {
            const QString src = pickFile(QStringLiteral("Visual Pinball tables (*.vpx)"),
                                        QStringLiteral("Your copy of %1 (it is only read)").arg(r.buildsOn ? r.fromDescribe : r.describe),
                                        QStringLiteral("vpx_source_dir"));
            if (!src.isEmpty()) res = run(src);
            else if (res.err.isEmpty()) res.err = QStringLiteral("no table chosen");
        }
        log.push_back(res.ok ? QStringLiteral("%1: patch rev %2").arg(r.name).arg(res.rev) : QStringLiteral("%1: %2").arg(r.name, res.err));
    }
    fillTables();
    if (!log.isEmpty()) QMessageBox::information(this, QStringLiteral("UnSpike: Tables"), log.join(QStringLiteral("\n")));
#else
    Q_UNUSED(all);
#endif
}
