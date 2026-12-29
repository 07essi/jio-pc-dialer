#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMainWindow>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTabWidget>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>

namespace {

constexpr const char* kSocketName = "jio-pc-dialer-gui-v1";
constexpr const char* kProjectDir = "/home/sanchit/Projects/jio-pc-dialer";
constexpr const char* kRingtonePath = "/usr/share/sounds/freedesktop/stereo/phone-incoming-call.oga";
constexpr const char* kIconPath = "/home/sanchit/.local/share/icons/hicolor/scalable/apps/jio-dialer.svg";

QString configDirPath() {
    return QDir::homePath() + "/.config/jio-pc-dialer";
}

QString dialerConfPath() {
    return configDirPath() + "/dialer.conf";
}

QString guiConfPath() {
    return configDirPath() + "/gui.conf";
}

QString historyPath() {
    return configDirPath() + "/history.tsv";
}

QString autostartDesktopPath() {
    return QDir::homePath() + "/.config/autostart/jio-dialer-gui.desktop";
}

QIcon makeCallIcon(const QColor& bgColor, const QColor& dotColor = QColor()) {
    const int size = 128;
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);

    // Outer green circle matching the WhatsApp-style call logo
    p.setPen(Qt::NoPen);
    p.setBrush(bgColor);
    p.drawEllipse(6, 6, size - 12, size - 12);

    // Subtle inner highlight ring
    p.setPen(QPen(QColor(255, 255, 255, 50), 3));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(8, 8, size - 16, size - 16);

    // Classic handset icon in white
    p.save();
    p.translate(size / 2.0, size / 2.0);
    p.scale(size / 128.0, size / 128.0);
    QPainterPath handset;
    handset.moveTo(-26, -24);
    handset.cubicTo(-30, -18, -31, -6, -24, 6);
    handset.cubicTo(-18, 17, -9, 25, 4, 30);
    handset.cubicTo(15, 34, 24, 31, 28, 25);
    handset.lineTo(31, 19);
    handset.cubicTo(32, 16, 30, 13, 27, 11);
    handset.lineTo(15, 5);
    handset.cubicTo(12, 4, 9, 5, 7, 8);
    handset.lineTo(3, 13);
    handset.cubicTo(-3, 10, -9, 4, -12, -3);
    handset.lineTo(-7, -7);
    handset.cubicTo(-4, -9, -3, -12, -5, -15);
    handset.lineTo(-11, -27);
    handset.cubicTo(-13, -30, -16, -32, -19, -31);
    handset.lineTo(-25, -28);
    handset.closeSubpath();

    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawPath(handset);
    p.restore();

    if (dotColor.isValid()) {
        p.setPen(QPen(QColor("#11161b"), 4));
        p.setBrush(dotColor);
        p.drawEllipse(size - 38, size - 38, 28, 28);
    }

    return QIcon(pm);
}

QString formatDuration(int secs) {
    if (secs < 0) secs = 0;
    int m = secs / 60;
    int s = secs % 60;
    return QString("%1:%2")
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0'));
}

QString extractSimpleNumber(const QString& raw) {
    QString s = raw.trimmed();
    int lt = s.indexOf('<');
    int gt = (lt >= 0) ? s.indexOf('>', lt) : -1;
    if (lt >= 0 && gt > lt) {
        s = s.mid(lt + 1, gt - lt - 1);
    }
    if (s.startsWith("sip:", Qt::CaseInsensitive) || s.startsWith("tel:", Qt::CaseInsensitive)) {
        s = s.mid(4);
    }
    int semi = s.indexOf(';');
    if (semi >= 0) s = s.left(semi);
    int at = s.indexOf('@');
    if (at >= 0) s = s.left(at);
    return s.trimmed();
}

struct AppSettings {
    QString displayName;
    bool hideCallerId = false;
    QString routerHost = "192.168.29.1";
    bool startMinimized = true;
    bool ringtoneEnabled = true;
    bool incomingPopup = true;
};

AppSettings loadAllSettings() {
    AppSettings s;
    QFile df(dialerConfPath());
    if (df.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&df);
        while (!in.atEnd()) {
            const QString line = in.readLine();
            const int eq = line.indexOf('=');
            if (eq < 0) continue;
            const QString k = line.left(eq).trimmed();
            const QString v = line.mid(eq + 1).trimmed();
            if (k == "display_name") s.displayName = v;
            else if (k == "hide_caller_id") s.hideCallerId = (v == "1" || v.compare("true", Qt::CaseInsensitive) == 0);
        }
    }

    QFile gf(guiConfPath());
    if (gf.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&gf);
        while (!in.atEnd()) {
            const QString line = in.readLine();
            const int eq = line.indexOf('=');
            if (eq < 0) continue;
            const QString k = line.left(eq).trimmed();
            const QString v = line.mid(eq + 1).trimmed();
            if (k == "router_host" && !v.isEmpty()) s.routerHost = v;
            else if (k == "start_minimized") s.startMinimized = (v == "1" || v.compare("true", Qt::CaseInsensitive) == 0);
            else if (k == "ringtone_enabled") s.ringtoneEnabled = (v == "1" || v.compare("true", Qt::CaseInsensitive) == 0);
            else if (k == "incoming_popup") s.incomingPopup = (v == "1" || v.compare("true", Qt::CaseInsensitive) == 0);
        }
    }
    return s;
}

void saveDialerSettings(const AppSettings& s) {
    QDir().mkpath(configDirPath());
    QFile df(dialerConfPath());
    if (df.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream out(&df);
        out << "display_name=" << s.displayName << "\n";
        out << "hide_caller_id=" << (s.hideCallerId ? "1" : "0") << "\n";
    }
}

void saveGuiSettings(const AppSettings& s) {
    QDir().mkpath(configDirPath());
    QFile gf(guiConfPath());
    if (gf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream out(&gf);
        out << "router_host=" << s.routerHost << "\n";
        out << "start_minimized=" << (s.startMinimized ? "1" : "0") << "\n";
        out << "ringtone_enabled=" << (s.ringtoneEnabled ? "1" : "0") << "\n";
        out << "incoming_popup=" << (s.incomingPopup ? "1" : "0") << "\n";
    }
}

bool isAutostartEnabled() {
    return QFile::exists(autostartDesktopPath());
}

void setAutostartEnabled(bool enabled) {
    const QString path = autostartDesktopPath();
    if (!enabled) {
        QFile::remove(path);
        return;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QTextStream out(&f);
        out << "[Desktop Entry]\n"
            << "Type=Application\n"
            << "Name=JioFiber Dialer\n"
            << "Comment=JioFiber Landline VoIP Dialer & Incoming Call Tray\n"
            << "Exec=/home/sanchit/.local/bin/jio-dialer-gui --minimized\n"
            << "Icon=" << kIconPath << "\n"
            << "Terminal=false\n"
            << "Categories=Network;Telephony;\n"
            << "X-KDE-autostart-after=panel\n";
    }
}

class IncomingCallDialog : public QDialog {
public:
    QLabel* titleLabel = nullptr;
    QLabel* callerLabel = nullptr;
    QLabel* rawLabel = nullptr;
    QPushButton* answerBtn = nullptr;
    QPushButton* rejectBtn = nullptr;

    explicit IncomingCallDialog(QWidget* parent = nullptr) : QDialog(parent) {
        setWindowTitle("Incoming JioFiber Call");
        setWindowIcon(makeCallIcon(QColor("#25D366"), QColor("#F59E0B")));
        setWindowFlags(Qt::Dialog | Qt::WindowStaysOnTopHint | Qt::WindowCloseButtonHint);
        setModal(false);
        setFixedWidth(360);

        setStyleSheet(
            "QDialog { background-color: #161b22; color: #f0f6fc; border: 2px solid #25D366; border-radius: 12px; }"
            "QLabel { color: #f0f6fc; }"
            "QPushButton#answerBtn { background-color: #25D366; color: #0b141a; font-weight: 700; font-size: 14px; "
            "  border-radius: 8px; padding: 10px 18px; border: none; }"
            "QPushButton#answerBtn:hover { background-color: #2ee673; }"
            "QPushButton#rejectBtn { background-color: #e5484d; color: #ffffff; font-weight: 700; font-size: 14px; "
            "  border-radius: 8px; padding: 10px 18px; border: none; }"
            "QPushButton#rejectBtn:hover { background-color: #f25c61; }");

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(18, 16, 18, 16);
        root->setSpacing(10);

        auto* topRow = new QHBoxLayout();
        auto* iconLbl = new QLabel(this);
        iconLbl->setPixmap(makeCallIcon(QColor("#25D366")).pixmap(44, 44));
        topRow->addWidget(iconLbl);

        auto* textCol = new QVBoxLayout();
        textCol->setSpacing(2);
        titleLabel = new QLabel("Incoming JioFiber Call", this);
        titleLabel->setStyleSheet("font-size: 12px; color: #25D366; font-weight: 700;");
        callerLabel = new QLabel("Unknown", this);
        callerLabel->setStyleSheet("font-size: 18px; font-weight: 700;");
        callerLabel->setWordWrap(true);
        rawLabel = new QLabel("", this);
        rawLabel->setStyleSheet("font-size: 11px; color: #8b949e;");
        rawLabel->setWordWrap(true);
        textCol->addWidget(titleLabel);
        textCol->addWidget(callerLabel);
        textCol->addWidget(rawLabel);
        topRow->addLayout(textCol, 1);
        root->addLayout(topRow);

        auto* btnRow = new QHBoxLayout();
        btnRow->setSpacing(10);
        answerBtn = new QPushButton("Answer", this);
        answerBtn->setObjectName("answerBtn");
        rejectBtn = new QPushButton("Decline", this);
        rejectBtn->setObjectName("rejectBtn");
        btnRow->addWidget(answerBtn, 1);
        btnRow->addWidget(rejectBtn, 1);
        root->addLayout(btnRow);
    }

    void showCaller(const QString& caller, const QString& rawUri) {
        callerLabel->setText(caller.isEmpty() ? "Unknown Caller" : caller);
        rawLabel->setText(rawUri);
        if (QScreen* scr = QGuiApplication::primaryScreen()) {
            const QRect geom = scr->availableGeometry();
            adjustSize();
            move(geom.right() - width() - 20, geom.bottom() - height() - 20);
        }
        show();
        raise();
        activateWindow();
    }
};

class JioDialerWindow : public QMainWindow {
public:
    AppSettings settings;
    bool registered = false;
    QString msisdn;
    QString audioInfo = "pipewire";
    bool callActive = false;
    bool callIncomingRinging = false;
    bool callConnected = false;
    bool callMuted = false;
    QString currentCallDir = "OUT";
    QString currentCallerDisplay;
    QString currentCallNumber;
    int callElapsedSecs = 0;
    bool intentionalStop = false;
    bool quitting = false;

    QProcess* backendProc = nullptr;
    QProcess* ringProc = nullptr;
    QTimer* ringTimer = nullptr;
    QTimer* durationTimer = nullptr;
    QTimer* restartTimer = nullptr;
    QString stdoutBuf;

    QSystemTrayIcon* tray = nullptr;
    QAction* trayStatusAct = nullptr;
    QAction* trayAnswerAct = nullptr;
    QAction* trayHangupAct = nullptr;
    QAction* trayHideIdAct = nullptr;
    QAction* trayAutostartAct = nullptr;

    IncomingCallDialog* incomingDlg = nullptr;

    // Header / Dialer UI
    QLabel* headerBadge = nullptr;
    QLabel* headerSub = nullptr;
    QFrame* activeCallCard = nullptr;
    QLabel* activeCallerLbl = nullptr;
    QLabel* activeStateLbl = nullptr;
    QPushButton* answerCardBtn = nullptr;
    QPushButton* muteBtn = nullptr;
    QPushButton* hangupBtn = nullptr;

    QLineEdit* numberEdit = nullptr;
    QPushButton* callBtn = nullptr;
    QLabel* callFeedbackLbl = nullptr;
    QListWidget* historyList = nullptr;

    // Settings UI
    QLineEdit* routerHostEdit = nullptr;
    QLineEdit* displayNameEdit = nullptr;
    QCheckBox* hideIdCheck = nullptr;
    QCheckBox* autostartCheck = nullptr;
    QCheckBox* startMinCheck = nullptr;
    QCheckBox* incomingPopupCheck = nullptr;
    QCheckBox* ringtoneCheck = nullptr;
    QLabel* audioStatusLbl = nullptr;

    // Logs UI
    QPlainTextEdit* logView = nullptr;

    explicit JioDialerWindow(bool startMinimizedArg) {
        settings = loadAllSettings();
        setWindowTitle("JioFiber Dialer");
        setWindowIcon(makeCallIcon(QColor("#25D366")));
        resize(430, 680);

        applyDarkTheme();
        buildUi();
        setupTray();
        setupTimers();

        incomingDlg = new IncomingCallDialog(nullptr);
        connect(incomingDlg->answerBtn, &QPushButton::clicked, this, [this]() { answerCall(); });
        connect(incomingDlg->rejectBtn, &QPushButton::clicked, this, [this]() { hangupCall(); });

        loadHistory();
        syncSettingsToUi();
        startBackend(false);

        if (startMinimizedArg && settings.startMinimized) {
            hide();
        } else {
            show();
        }
    }

    ~JioDialerWindow() override {
        stopRingtone();
    }

    void toggleVisible() {
        if (isVisible() && !isMinimized()) {
            hide();
        } else {
            showNormal();
            raise();
            activateWindow();
        }
    }

    void showAndRaise() {
        showNormal();
        raise();
        activateWindow();
    }

    void quitApplication() {
        quitting = true;
        intentionalStop = true;
        stopRingtone();
        if (restartTimer) restartTimer->stop();
        if (backendProc && backendProc->state() != QProcess::NotRunning) {
            backendProc->write("quit\n");
            backendProc->closeWriteChannel();
            if (!backendProc->waitForFinished(2500)) {
                backendProc->terminate();
                if (!backendProc->waitForFinished(1000)) {
                    backendProc->kill();
                }
            }
        }
        if (incomingDlg) incomingDlg->close();
        QApplication::quit();
    }

protected:
    void closeEvent(QCloseEvent* ev) override {
        if (!quitting) {
            ev->ignore();
            hide();
            return;
        }
        QMainWindow::closeEvent(ev);
    }

private:
    void applyDarkTheme() {
        setStyleSheet(
            "QMainWindow, QWidget#centralWidget { background-color: #11161b; color: #f0f6fc; }"
            "QTabWidget::pane { border: 1px solid #262e38; border-radius: 8px; background: #161b22; }"
            "QTabBar::tab { background: #1c232b; color: #8b949e; padding: 8px 18px; border-top-left-radius: 6px; "
            "  border-top-right-radius: 6px; margin-right: 4px; font-weight: 600; }"
            "QTabBar::tab:selected { background: #161b22; color: #f0f6fc; border-bottom: 2px solid #25D366; }"
            "QGroupBox { border: 1px solid #262e38; border-radius: 8px; margin-top: 12px; padding-top: 10px; font-weight: 700; color: #c9d1d9; }"
            "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 6px; }"
            "QLineEdit { background: #0d1117; border: 1px solid #30363d; border-radius: 8px; padding: 8px 12px; color: #f0f6fc; font-size: 14px; }"
            "QLineEdit:focus { border-color: #25D366; }"
            "QPushButton { background: #21262d; border: 1px solid #30363d; border-radius: 8px; padding: 8px 14px; color: #f0f6fc; font-weight: 600; }"
            "QPushButton:hover { background: #2b313a; }"
            "QPushButton#dialKey { font-size: 17px; font-weight: 700; padding: 12px; background: #1c2229; border-radius: 10px; }"
            "QPushButton#dialKey:hover { background: #28313b; }"
            "QPushButton#callBtn { background: #25D366; color: #0b141a; font-size: 15px; font-weight: 700; border: none; padding: 11px; }"
            "QPushButton#callBtn:hover { background: #2ee673; }"
            "QPushButton#hangupBtn { background: #e5484d; color: #ffffff; font-weight: 700; border: none; padding: 9px 14px; }"
            "QPushButton#hangupBtn:hover { background: #f25c61; }"
            "QPushButton#answerBtn { background: #25D366; color: #0b141a; font-weight: 700; border: none; padding: 9px 14px; }"
            "QListWidget { background: #0d1117; border: 1px solid #262e38; border-radius: 8px; padding: 4px; color: #f0f6fc; }"
            "QListWidget::item { padding: 7px 8px; border-bottom: 1px solid #1c2229; }"
            "QListWidget::item:selected { background: #1f2a35; border-radius: 6px; }"
            "QPlainTextEdit { background: #0d1117; border: 1px solid #262e38; border-radius: 8px; color: #c9d1d9; font-family: monospace; font-size: 11px; }"
            "QCheckBox { color: #e6edf3; spacing: 8px; }");
    }

    void buildUi() {
        auto* central = new QWidget(this);
        central->setObjectName("centralWidget");
        setCentralWidget(central);

        auto* root = new QVBoxLayout(central);
        root->setContentsMargins(14, 14, 14, 14);
        root->setSpacing(10);

        // Top header bar
        auto* hdrRow = new QHBoxLayout();
        auto* logoLbl = new QLabel(this);
        logoLbl->setPixmap(makeCallIcon(QColor("#25D366")).pixmap(38, 38));
        hdrRow->addWidget(logoLbl);

        auto* titleCol = new QVBoxLayout();
        titleCol->setSpacing(1);
        auto* titleLbl = new QLabel("JioFiber Landline", this);
        titleLbl->setStyleSheet("font-size: 16px; font-weight: 700;");
        headerSub = new QLabel("Starting SIP engine...", this);
        headerSub->setStyleSheet("font-size: 12px; color: #8b949e;");
        titleCol->addWidget(titleLbl);
        titleCol->addWidget(headerSub);
        hdrRow->addLayout(titleCol, 1);

        headerBadge = new QLabel("OFFLINE", this);
        headerBadge->setStyleSheet("background: #30363d; color: #f0f6fc; padding: 4px 10px; border-radius: 10px; font-size: 11px; font-weight: 700;");
        hdrRow->addWidget(headerBadge);
        root->addLayout(hdrRow);

        // Active call banner
        activeCallCard = new QFrame(this);
        activeCallCard->setStyleSheet("QFrame { background: #14261c; border: 1px solid #25D366; border-radius: 10px; }");
        auto* cardLay = new QVBoxLayout(activeCallCard);
        cardLay->setContentsMargins(12, 10, 12, 10);
        cardLay->setSpacing(6);

        activeCallerLbl = new QLabel("", activeCallCard);
        activeCallerLbl->setStyleSheet("font-size: 15px; font-weight: 700; border: none;");
        activeStateLbl = new QLabel("", activeCallCard);
        activeStateLbl->setStyleSheet("font-size: 12px; color: #9be9a8; border: none;");
        cardLay->addWidget(activeCallerLbl);
        cardLay->addWidget(activeStateLbl);

        auto* callBtns = new QHBoxLayout();
        answerCardBtn = new QPushButton("Answer", activeCallCard);
        answerCardBtn->setObjectName("answerBtn");
        muteBtn = new QPushButton("Mute Mic", activeCallCard);
        hangupBtn = new QPushButton("Hang Up", activeCallCard);
        hangupBtn->setObjectName("hangupBtn");
        callBtns->addWidget(answerCardBtn);
        callBtns->addWidget(muteBtn);
        callBtns->addWidget(hangupBtn);
        cardLay->addLayout(callBtns);
        activeCallCard->hide();
        root->addWidget(activeCallCard);

        connect(answerCardBtn, &QPushButton::clicked, this, [this]() { answerCall(); });
        connect(muteBtn, &QPushButton::clicked, this, [this]() { toggleMute(); });
        connect(hangupBtn, &QPushButton::clicked, this, [this]() { hangupCall(); });

        // Tabs
        auto* tabs = new QTabWidget(this);
        root->addWidget(tabs, 1);

        // --- Tab 1: Dialer ---
        auto* dialTab = new QWidget(this);
        auto* dialLay = new QVBoxLayout(dialTab);
        dialLay->setContentsMargins(12, 12, 12, 12);
        dialLay->setSpacing(10);

        auto* numRow = new QHBoxLayout();
        numberEdit = new QLineEdit(dialTab);
        numberEdit->setPlaceholderText("Enter phone number (e.g. 9876543210)");
        numberEdit->setStyleSheet("font-size: 17px; font-weight: 600; padding: 10px 12px;");
        auto* backBtn = new QPushButton("⌫", dialTab);
        backBtn->setFixedWidth(44);
        numRow->addWidget(numberEdit, 1);
        numRow->addWidget(backBtn);
        dialLay->addLayout(numRow);

        connect(backBtn, &QPushButton::clicked, this, [this]() {
            QString t = numberEdit->text();
            if (!t.isEmpty()) {
                t.chop(1);
                numberEdit->setText(t);
            }
        });
        connect(numberEdit, &QLineEdit::returnPressed, this, [this]() { makeCallFromInput(); });

        auto* padGrid = new QGridLayout();
        padGrid->setSpacing(8);
        const QStringList keys = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "*", "0", "#"};
        for (int i = 0; i < keys.size(); ++i) {
            const QString k = keys[i];
            auto* b = new QPushButton(k, dialTab);
            b->setObjectName("dialKey");
            padGrid->addWidget(b, i / 3, i % 3);
            connect(b, &QPushButton::clicked, this, [this, k]() { onDialKey(k); });
        }
        dialLay->addLayout(padGrid);

        auto* actionRow = new QHBoxLayout();
        auto* plusBtn = new QPushButton("+", dialTab);
        plusBtn->setFixedWidth(48);
        connect(plusBtn, &QPushButton::clicked, this, [this]() { numberEdit->setText(numberEdit->text() + "+"); });
        callBtn = new QPushButton("Call", dialTab);
        callBtn->setObjectName("callBtn");
        connect(callBtn, &QPushButton::clicked, this, [this]() { makeCallFromInput(); });
        auto* clrBtn = new QPushButton("Clear", dialTab);
        clrBtn->setFixedWidth(64);
        connect(clrBtn, &QPushButton::clicked, this, [this]() { numberEdit->clear(); });
        actionRow->addWidget(plusBtn);
        actionRow->addWidget(callBtn, 1);
        actionRow->addWidget(clrBtn);
        dialLay->addLayout(actionRow);

        callFeedbackLbl = new QLabel("", dialTab);
        callFeedbackLbl->setWordWrap(true);
        callFeedbackLbl->setStyleSheet("font-size: 12px; color: #8b949e; padding: 2px 4px;");
        callFeedbackLbl->hide();
        dialLay->addWidget(callFeedbackLbl);

        auto* histHdr = new QHBoxLayout();
        auto* histLbl = new QLabel("Recent Calls", dialTab);
        histLbl->setStyleSheet("font-weight: 700; color: #c9d1d9;");
        auto* clearHistBtn = new QPushButton("Clear", dialTab);
        clearHistBtn->setStyleSheet("padding: 3px 10px; font-size: 11px;");
        histHdr->addWidget(histLbl);
        histHdr->addStretch();
        histHdr->addWidget(clearHistBtn);
        dialLay->addLayout(histHdr);

        historyList = new QListWidget(dialTab);
        dialLay->addWidget(historyList, 1);

        connect(clearHistBtn, &QPushButton::clicked, this, [this]() {
            historyList->clear();
            QFile::remove(historyPath());
        });
        connect(historyList, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
            const QString num = it->data(Qt::UserRole).toString();
            if (!num.isEmpty()) numberEdit->setText(num);
        });
        connect(historyList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* it) {
            const QString num = it->data(Qt::UserRole).toString();
            if (!num.isEmpty()) {
                numberEdit->setText(num);
                makeCallFromInput();
            }
        });

        tabs->addTab(dialTab, "Dialer");

        // --- Tab 2: Settings ---
        auto* setTab = new QWidget(this);
        auto* setLay = new QVBoxLayout(setTab);
        setLay->setContentsMargins(12, 12, 12, 12);
        setLay->setSpacing(10);

        auto* callerGrp = new QGroupBox("Caller ID & Privacy", setTab);
        auto* callerLay = new QVBoxLayout(callerGrp);
        auto* nameRow = new QHBoxLayout();
        displayNameEdit = new QLineEdit(callerGrp);
        displayNameEdit->setPlaceholderText("Outgoing Display Name (optional)");
        auto* saveNameBtn = new QPushButton("Save & Apply", callerGrp);
        nameRow->addWidget(displayNameEdit, 1);
        nameRow->addWidget(saveNameBtn);
        callerLay->addLayout(nameRow);

        hideIdCheck = new QCheckBox("Hide Outgoing Caller ID (Anonymous + Privacy: id)", callerGrp);
        callerLay->addWidget(hideIdCheck);
        setLay->addWidget(callerGrp);

        connect(saveNameBtn, &QPushButton::clicked, this, [this]() { applyDisplayName(); });
        connect(displayNameEdit, &QLineEdit::returnPressed, this, [this]() { applyDisplayName(); });
        connect(hideIdCheck, &QCheckBox::toggled, this, [this](bool on) { applyHideCallerId(on); });

        auto* netGrp = new QGroupBox("JioFiber Router & SIP Account", setTab);
        auto* netLay = new QVBoxLayout(netGrp);
        auto* routerRow = new QHBoxLayout();
        routerRow->addWidget(new QLabel("Router IP:", netGrp));
        routerHostEdit = new QLineEdit(netGrp);
        auto* applyRouterBtn = new QPushButton("Save & Reconnect", netGrp);
        routerRow->addWidget(routerHostEdit, 1);
        routerRow->addWidget(applyRouterBtn);
        netLay->addLayout(routerRow);

        auto* netBtns = new QHBoxLayout();
        auto* reregBtn = new QPushButton("Re-register SIP", netGrp);
        auto* reprovBtn = new QPushButton("Force Re-provision", netGrp);
        netBtns->addWidget(reregBtn);
        netBtns->addWidget(reprovBtn);
        netLay->addLayout(netBtns);
        setLay->addWidget(netGrp);

        connect(applyRouterBtn, &QPushButton::clicked, this, [this]() {
            const QString host = routerHostEdit->text().trimmed();
            if (host.isEmpty()) return;
            settings.routerHost = host;
            saveGuiSettings(settings);
            restartBackend(false);
        });
        connect(reregBtn, &QPushButton::clicked, this, [this]() { sendCommand("reregister"); });
        connect(reprovBtn, &QPushButton::clicked, this, [this]() { restartBackend(true); });

        auto* audGrp = new QGroupBox("Audio & Alerts", setTab);
        auto* audLay = new QVBoxLayout(audGrp);
        audioStatusLbl = new QLabel("Audio Device: pipewire", audGrp);
        audioStatusLbl->setStyleSheet("color: #8b949e; font-size: 12px;");
        audLay->addWidget(audioStatusLbl);
        auto* audBtns = new QHBoxLayout();
        auto* refreshAudBtn = new QPushButton("Refresh Audio Devices", audGrp);
        auto* testRingBtn = new QPushButton("Test Ringtone", audGrp);
        audBtns->addWidget(refreshAudBtn);
        audBtns->addWidget(testRingBtn);
        audLay->addLayout(audBtns);

        incomingPopupCheck = new QCheckBox("Show always-on-top popup for incoming calls", audGrp);
        ringtoneCheck = new QCheckBox("Play ringtone on incoming calls", audGrp);
        audLay->addWidget(incomingPopupCheck);
        audLay->addWidget(ringtoneCheck);
        setLay->addWidget(audGrp);

        connect(refreshAudBtn, &QPushButton::clicked, this, [this]() { sendCommand("audio"); });
        connect(testRingBtn, &QPushButton::clicked, this, [this]() {
            if (QFile::exists(kRingtonePath)) {
                QProcess::startDetached("pw-play", {kRingtonePath});
            }
        });
        connect(incomingPopupCheck, &QCheckBox::toggled, this, [this](bool on) {
            settings.incomingPopup = on;
            saveGuiSettings(settings);
        });
        connect(ringtoneCheck, &QCheckBox::toggled, this, [this](bool on) {
            settings.ringtoneEnabled = on;
            saveGuiSettings(settings);
        });

        auto* sysGrp = new QGroupBox("System Startup & Tray", setTab);
        auto* sysLay = new QVBoxLayout(sysGrp);
        autostartCheck = new QCheckBox("Start automatically when system logs in", sysGrp);
        startMinCheck = new QCheckBox("Start minimized in system tray", sysGrp);
        sysLay->addWidget(autostartCheck);
        sysLay->addWidget(startMinCheck);

        auto* quitFullBtn = new QPushButton("Quit JioFiber Dialer Completely", sysGrp);
        quitFullBtn->setObjectName("hangupBtn");
        sysLay->addWidget(quitFullBtn);
        setLay->addWidget(sysGrp);
        setLay->addStretch();

        connect(autostartCheck, &QCheckBox::toggled, this, [this](bool on) {
            setAutostartEnabled(on);
            if (trayAutostartAct) trayAutostartAct->setChecked(on);
        });
        connect(startMinCheck, &QCheckBox::toggled, this, [this](bool on) {
            settings.startMinimized = on;
            saveGuiSettings(settings);
        });
        connect(quitFullBtn, &QPushButton::clicked, this, [this]() { quitApplication(); });

        tabs->addTab(setTab, "Settings");

        // --- Tab 3: Logs ---
        auto* logTab = new QWidget(this);
        auto* logLay = new QVBoxLayout(logTab);
        logLay->setContentsMargins(12, 12, 12, 12);
        logLay->setSpacing(8);
        logView = new QPlainTextEdit(logTab);
        logView->setReadOnly(true);
        logView->setMaximumBlockCount(400);
        auto* clrLogBtn = new QPushButton("Clear Logs", logTab);
        connect(clrLogBtn, &QPushButton::clicked, logView, &QPlainTextEdit::clear);
        logLay->addWidget(logView, 1);
        logLay->addWidget(clrLogBtn, 0, Qt::AlignRight);
        tabs->addTab(logTab, "Logs");
    }

    void setupTray() {
        tray = new QSystemTrayIcon(makeCallIcon(QColor("#25D366"), QColor("#F59E0B")), this);
        tray->setToolTip("JioFiber Dialer — Starting...");

        auto* menu = new QMenu(this);
        trayStatusAct = menu->addAction("Status: Connecting...");
        trayStatusAct->setEnabled(false);
        menu->addSeparator();

        auto* openAct = menu->addAction("Open Dialer");
        connect(openAct, &QAction::triggered, this, [this]() { showAndRaise(); });

        trayAnswerAct = menu->addAction("Answer Incoming Call");
        trayAnswerAct->setVisible(false);
        connect(trayAnswerAct, &QAction::triggered, this, [this]() { answerCall(); });

        trayHangupAct = menu->addAction("Hang Up / Reject");
        trayHangupAct->setVisible(false);
        connect(trayHangupAct, &QAction::triggered, this, [this]() { hangupCall(); });

        menu->addSeparator();
        trayHideIdAct = menu->addAction("Hide Outgoing Caller ID");
        trayHideIdAct->setCheckable(true);
        trayHideIdAct->setChecked(settings.hideCallerId);
        connect(trayHideIdAct, &QAction::toggled, this, [this](bool on) {
            if (hideIdCheck && hideIdCheck->isChecked() != on) {
                hideIdCheck->setChecked(on);
            } else {
                applyHideCallerId(on);
            }
        });

        trayAutostartAct = menu->addAction("Start at Login");
        trayAutostartAct->setCheckable(true);
        trayAutostartAct->setChecked(isAutostartEnabled());
        connect(trayAutostartAct, &QAction::toggled, this, [this](bool on) {
            if (autostartCheck && autostartCheck->isChecked() != on) {
                autostartCheck->setChecked(on);
            } else {
                setAutostartEnabled(on);
            }
        });

        auto* reprovAct = menu->addAction("Re-provision Account");
        connect(reprovAct, &QAction::triggered, this, [this]() { restartBackend(true); });

        menu->addSeparator();
        auto* quitAct = menu->addAction("Quit");
        connect(quitAct, &QAction::triggered, this, [this]() { quitApplication(); });

        tray->setContextMenu(menu);
        connect(tray, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
            if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
                toggleVisible();
            }
        });
        tray->show();
    }

    void setupTimers() {
        durationTimer = new QTimer(this);
        durationTimer->setInterval(1000);
        connect(durationTimer, &QTimer::timeout, this, [this]() {
            if (callConnected) {
                callElapsedSecs++;
                updateCallUi();
            }
        });

        ringTimer = new QTimer(this);
        ringTimer->setInterval(2600);
        connect(ringTimer, &QTimer::timeout, this, [this]() { playRingtoneOnce(); });

        restartTimer = new QTimer(this);
        restartTimer->setSingleShot(true);
        restartTimer->setInterval(5000);
        connect(restartTimer, &QTimer::timeout, this, [this]() {
            if (!quitting) startBackend(false);
        });
    }

    void syncSettingsToUi() {
        routerHostEdit->setText(settings.routerHost);
        displayNameEdit->setText(settings.displayName);
        {
            const bool prev = hideIdCheck->blockSignals(true);
            hideIdCheck->setChecked(settings.hideCallerId);
            hideIdCheck->blockSignals(prev);
        }
        {
            const bool prev = autostartCheck->blockSignals(true);
            autostartCheck->setChecked(isAutostartEnabled());
            autostartCheck->blockSignals(prev);
        }
        startMinCheck->setChecked(settings.startMinimized);
        incomingPopupCheck->setChecked(settings.incomingPopup);
        ringtoneCheck->setChecked(settings.ringtoneEnabled);
    }

    void startBackend(bool reprovision) {
        if (backendProc) {
            intentionalStop = true;
            if (backendProc->state() != QProcess::NotRunning) {
                backendProc->write("quit\n");
                backendProc->closeWriteChannel();
                if (!backendProc->waitForFinished(1500)) {
                    backendProc->terminate();
                    backendProc->waitForFinished(800);
                }
            }
            backendProc->deleteLater();
            backendProc = nullptr;
        }

        intentionalStop = false;
        registered = false;
        updateStatusUi("Connecting...");

        backendProc = new QProcess(this);
        backendProc->setWorkingDirectory(kProjectDir);
        backendProc->setProcessChannelMode(QProcess::MergedChannels);

        QStringList args = {
            QString("%1/jio_dialer.py").arg(kProjectDir),
            "--host", settings.routerHost,
            "--events"
        };
        if (reprovision) args << "--reprovision";

        connect(backendProc, &QProcess::readyReadStandardOutput, this, [this]() { onBackendOutput(); });
        connect(backendProc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                this, [this](int code, QProcess::ExitStatus) {
                    appendLog(QString("[GUI] SIP backend exited (code=%1)").arg(code));
                    registered = false;
                    if (callActive) {
                        finishCallState("Disconnected");
                    }
                    updateStatusUi("Disconnected");
                    if (!quitting && !intentionalStop) {
                        appendLog("[GUI] Reconnecting in 5 seconds...");
                        restartTimer->start();
                    }
                });

        appendLog(QString("[GUI] Launching backend (host=%1%2)")
                      .arg(settings.routerHost, reprovision ? ", reprovision" : ""));
        backendProc->start("python3", args);
    }

    void restartBackend(bool reprovision) {
        startBackend(reprovision);
    }

    void sendCommand(const QString& cmd) {
        if (!backendProc || backendProc->state() != QProcess::Running) {
            appendLog("[GUI] Cannot send command; backend not running.");
            return;
        }
        backendProc->write((cmd + "\n").toUtf8());
    }

    void onBackendOutput() {
        if (!backendProc) return;
        stdoutBuf += QString::fromUtf8(backendProc->readAllStandardOutput());
        int idx;
        while ((idx = stdoutBuf.indexOf('\n')) >= 0) {
            QString line = stdoutBuf.left(idx).trimmed();
            stdoutBuf = stdoutBuf.mid(idx + 1);
            while (line.startsWith("> ")) {
                line = line.mid(2).trimmed();
            }
            if (line.isEmpty() || line == ">") continue;
            if (line.startsWith("Provisioned Jio number:")) {
                const QStringList parts = line.split(' ');
                if (parts.size() >= 4) msisdn = parts[3];
            }
            const int evtPos = line.indexOf("[EVT] ");
            if (evtPos >= 0) {
                if (evtPos > 0) appendLog(line.left(evtPos).trimmed());
                handleEvent(line.mid(evtPos + 6));
            } else {
                appendLog(line);
            }
        }
    }

    void handleEvent(const QString& evt) {
        if (evt.startsWith("REG ")) {
            const QString rest = evt.mid(4);
            const int sp1 = rest.indexOf(' ');
            const int sp2 = (sp1 >= 0) ? rest.indexOf(' ', sp1 + 1) : -1;
            const bool ok = (sp1 > 0 && rest.left(sp1) == "1");
            const QString code = (sp1 >= 0 && sp2 > sp1) ? rest.mid(sp1 + 1, sp2 - sp1 - 1) : "";
            const QString reason = (sp2 >= 0) ? rest.mid(sp2 + 1) : "";
            registered = ok;
            updateStatusUi(ok ? QString("Registered (%1)").arg(msisdn.isEmpty() ? code : msisdn)
                              : QString("Offline (%1 %2)").arg(code, reason));
        } else if (evt.startsWith("AUDIO ")) {
            const QString info = evt.mid(6);
            audioInfo = info;
            audioStatusLbl->setText("Audio: " + info);
            appendLog("[AUDIO] " + info);
        } else if (evt.startsWith("INCOMING ")) {
            const QStringList f = evt.mid(9).split('|');
            const QString caller = f.value(0);
            const QString rawUri = f.value(1);
            callActive = true;
            callIncomingRinging = true;
            callConnected = false;
            callMuted = false;
            currentCallDir = "IN";
            currentCallerDisplay = caller;
            currentCallNumber = extractSimpleNumber(caller);
            if (currentCallNumber.isEmpty()) currentCallNumber = extractSimpleNumber(rawUri);
            callElapsedSecs = 0;
            updateCallUi();
            startRingtone();
            if (settings.incomingPopup) {
                incomingDlg->showCaller(caller, rawUri);
            }
            QProcess::startDetached("notify-send",
                                    {"-u", "critical", "-i", kIconPath,
                                     "Incoming JioFiber Call", caller});
            tray->showMessage("Incoming JioFiber Call", caller, QSystemTrayIcon::Information, 6000);
        } else if (evt.startsWith("CALL ")) {
            const QStringList f = evt.mid(5).split('|');
            const QString state = f.value(0);
            const QString caller = f.value(1);
            const QString remote = f.value(2);
            const QString code = f.value(3);
            const QString reason = f.value(4);

            if (!caller.isEmpty() && caller != "Unknown") {
                currentCallerDisplay = caller;
            }
            if (currentCallNumber.isEmpty()) {
                currentCallNumber = extractSimpleNumber(remote);
            }

            if (state == "CALLING" || state == "EARLY" || state == "CONNECTING") {
                callActive = true;
                if (state == "EARLY" && callIncomingRinging) {
                    // still incoming ringing
                }
                updateCallUi(state);
            } else if (state == "CONFIRMED") {
                callActive = true;
                callIncomingRinging = false;
                if (!callConnected) {
                    callConnected = true;
                    callElapsedSecs = 0;
                    durationTimer->start();
                }
                stopRingtone();
                if (incomingDlg->isVisible()) incomingDlg->hide();
                updateCallUi("Connected");
            } else if (state == "DISCONNECTED") {
                QString endReason = reason.isEmpty() ? "Ended" : QString("%1 (%2)").arg(reason, code);
                finishCallState(endReason);
            }
        } else if (evt.startsWith("MUTE ")) {
            callMuted = (evt.mid(5).trimmed() == "1");
            updateCallUi();
        } else if (evt.startsWith("SIP_ERR ")) {
            appendLog("[SIP ERR] " + evt.mid(8));
        }
    }

    void makeCallFromInput() {
        const QString num = numberEdit->text().trimmed();
        if (num.isEmpty()) return;
        if (!registered) {
            showFeedback("Not registered yet — wait for ONLINE status.", true);
            appendLog("[GUI] Not registered yet.");
            return;
        }
        if (callActive) {
            showFeedback("A call is already active.", true);
            appendLog("[GUI] A call is already active.");
            return;
        }
        callFeedbackLbl->hide();
        callActive = true;
        callIncomingRinging = false;
        callConnected = false;
        callMuted = false;
        currentCallDir = "OUT";
        currentCallerDisplay = num;
        currentCallNumber = num;
        callElapsedSecs = 0;
        updateCallUi("Dialing");
        sendCommand("call " + num);
    }

    void onDialKey(const QString& key) {
        if (callConnected) {
            sendCommand("dtmf " + key);
            appendLog("[DTMF] Sent " + key);
        } else {
            numberEdit->setText(numberEdit->text() + key);
        }
    }

    void answerCall() {
        stopRingtone();
        if (incomingDlg->isVisible()) incomingDlg->hide();
        sendCommand("answer");
    }

    void hangupCall() {
        stopRingtone();
        if (incomingDlg->isVisible()) incomingDlg->hide();
        sendCommand("hangup");
    }

    void toggleMute() {
        sendCommand(callMuted ? "unmute" : "mute");
    }

    void applyDisplayName() {
        settings.displayName = displayNameEdit->text().trimmed();
        saveDialerSettings(settings);
        sendCommand(settings.displayName.isEmpty() ? "name" : ("name " + settings.displayName));
    }

    void applyHideCallerId(bool on) {
        settings.hideCallerId = on;
        saveDialerSettings(settings);
        if (trayHideIdAct && trayHideIdAct->isChecked() != on) {
            const bool prev = trayHideIdAct->blockSignals(true);
            trayHideIdAct->setChecked(on);
            trayHideIdAct->blockSignals(prev);
        }
        sendCommand(on ? "hideid on" : "hideid off");
        if (registered) {
            updateStatusUi(QString("Registered (%1)").arg(msisdn));
        }
    }

    void showFeedback(const QString& text, bool isError) {
        if (!callFeedbackLbl) return;
        callFeedbackLbl->setText(text);
        callFeedbackLbl->setStyleSheet(
            isError
                ? "font-size: 12px; color: #ff7b72; background: #2d1619; border: 1px solid #6e2b30; border-radius: 6px; padding: 6px 8px;"
                : "font-size: 12px; color: #9be9a8; background: #14261c; border: 1px solid #255a36; border-radius: 6px; padding: 6px 8px;");
        callFeedbackLbl->show();
    }

    void finishCallState(const QString& endLabel) {
        stopRingtone();
        durationTimer->stop();
        if (incomingDlg->isVisible()) incomingDlg->hide();

        const bool failed = (!callConnected &&
                             (endLabel.contains("40") || endLabel.contains("48") ||
                              endLabel.contains("50") || endLabel.contains("60") ||
                              endLabel.contains("Forbidden", Qt::CaseInsensitive) ||
                              endLabel.contains("Not Found", Qt::CaseInsensitive)));
        if (failed) {
            showFeedback("Call failed: " + endLabel, true);
        } else if (callConnected) {
            showFeedback(QString("Call ended (%1)").arg(formatDuration(callElapsedSecs)), false);
        } else {
            showFeedback("Call ended: " + endLabel, false);
        }

        const QString dir = (currentCallDir == "IN" && !callConnected) ? "MISSED" : currentCallDir;
        recordHistory(dir,
                      currentCallerDisplay.isEmpty() ? currentCallNumber : currentCallerDisplay,
                      currentCallNumber.isEmpty() ? currentCallerDisplay : currentCallNumber,
                      callConnected ? callElapsedSecs : 0);

        callActive = false;
        callIncomingRinging = false;
        callConnected = false;
        callMuted = false;
        callElapsedSecs = 0;
        activeCallCard->hide();
        trayAnswerAct->setVisible(false);
        trayHangupAct->setVisible(false);
        updateStatusUi(registered ? QString("Registered (%1)").arg(msisdn) : "Offline");
        appendLog("[CALL] Ended: " + endLabel);
    }

    void updateStatusUi(const QString& statusText) {
        if (registered) {
            headerBadge->setText("ONLINE");
            headerBadge->setStyleSheet("background: #1a472a; color: #56d364; padding: 4px 10px; border-radius: 10px; font-size: 11px; font-weight: 700;");
            QString sub = msisdn.isEmpty() ? "Registered" : ("Number: +" + msisdn);
            if (settings.hideCallerId) sub += " • ID Hidden";
            headerSub->setText(sub);
            tray->setIcon(makeCallIcon(QColor("#25D366"), callActive ? QColor("#38BDF8") : QColor()));
        } else {
            headerBadge->setText("OFFLINE");
            headerBadge->setStyleSheet("background: #492323; color: #ff7b72; padding: 4px 10px; border-radius: 10px; font-size: 11px; font-weight: 700;");
            headerSub->setText(statusText);
            tray->setIcon(makeCallIcon(QColor("#3b434c"), QColor("#e5484d")));
        }
        tray->setToolTip("JioFiber Dialer — " + statusText);
        if (trayStatusAct) trayStatusAct->setText("Status: " + statusText);
    }

    void updateCallUi(const QString& stateText = QString()) {
        if (!callActive) {
            activeCallCard->hide();
            trayAnswerAct->setVisible(false);
            trayHangupAct->setVisible(false);
            return;
        }
        activeCallCard->show();
        activeCallerLbl->setText(currentCallerDisplay.isEmpty() ? currentCallNumber : currentCallerDisplay);
        QString st = stateText;
        if (callConnected) {
            st = QString("Connected • %1").arg(formatDuration(callElapsedSecs));
        } else if (callIncomingRinging && st.isEmpty()) {
            st = "Incoming Call — Ringing";
        } else if (st.isEmpty()) {
            st = "Calling...";
        }
        activeStateLbl->setText(st);
        answerCardBtn->setVisible(callIncomingRinging && !callConnected);
        muteBtn->setVisible(callConnected);
        muteBtn->setText(callMuted ? "Unmute Mic" : "Mute Mic");
        trayAnswerAct->setVisible(callIncomingRinging && !callConnected);
        trayHangupAct->setVisible(true);
        tray->setIcon(makeCallIcon(QColor("#25D366"),
                                   callIncomingRinging ? QColor("#F59E0B") : QColor("#38BDF8")));
    }

    void startRingtone() {
        if (!settings.ringtoneEnabled || !QFile::exists(kRingtonePath)) return;
        playRingtoneOnce();
        if (!ringTimer->isActive()) ringTimer->start();
    }

    void playRingtoneOnce() {
        if (!settings.ringtoneEnabled || !QFile::exists(kRingtonePath)) return;
        if (ringProc && ringProc->state() != QProcess::NotRunning) return;
        if (!ringProc) ringProc = new QProcess(this);
        ringProc->start("pw-play", {kRingtonePath});
    }

    void stopRingtone() {
        if (ringTimer) ringTimer->stop();
        if (ringProc && ringProc->state() != QProcess::NotRunning) {
            ringProc->kill();
            ringProc->waitForFinished(300);
        }
    }

    void recordHistory(const QString& dir, const QString& caller, const QString& num, int dur) {
        const QString ts = QDateTime::currentDateTime().toString("dd MMM HH:mm");
        QStringList lines;
        QFile f(historyPath());
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QTextStream in(&f);
            while (!in.atEnd()) {
                const QString l = in.readLine();
                if (!l.isEmpty()) lines << l;
            }
            f.close();
        }
        QString cleanCaller = caller;
        cleanCaller.replace('\t', ' ');
        QString cleanNum = num;
        cleanNum.replace('\t', ' ');
        lines.prepend(QString("%1\t%2\t%3\t%4\t%5")
                          .arg(ts, dir, cleanCaller, cleanNum)
                          .arg(dur));
        while (lines.size() > 50) lines.removeLast();

        QDir().mkpath(configDirPath());
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QTextStream out(&f);
            for (const QString& l : lines) out << l << "\n";
        }
        loadHistory();
    }

    void loadHistory() {
        historyList->clear();
        QFile f(historyPath());
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
        QTextStream in(&f);
        while (!in.atEnd()) {
            const QString line = in.readLine();
            const QStringList p = line.split('\t');
            if (p.size() < 5) continue;
            const QString ts = p[0];
            const QString dir = p[1];
            const QString caller = p[2];
            const QString num = p[3];
            const int dur = p[4].toInt();
            QString tag = (dir == "IN") ? "↙ IN" : (dir == "MISSED" ? "✕ MISSED" : "↗ OUT");
            QString durStr = dur > 0 ? (" • " + formatDuration(dur)) : "";
            auto* item = new QListWidgetItem(QString("%1  %2  (%3%4)").arg(tag, caller, ts, durStr));
            item->setData(Qt::UserRole, num);
            historyList->addItem(item);
        }
    }

    void appendLog(const QString& line) {
        if (logView) logView->appendPlainText(line);
    }
};

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("JioFiber Dialer");
    app.setQuitOnLastWindowClosed(false);

    bool startMinimized = false;
    for (int i = 1; i < argc; ++i) {
        if (QString(argv[i]) == "--minimized") {
            startMinimized = true;
        }
    }

    // Wake existing instance instead of creating duplicate SIP registration
    {
        QLocalSocket probe;
        probe.connectToServer(kSocketName);
        if (probe.waitForConnected(250)) {
            probe.write("SHOW\n");
            probe.waitForBytesWritten(250);
            return 0;
        }
    }

    QLocalServer::removeServer(kSocketName);
    QLocalServer server;
    if (!server.listen(kSocketName)) {
        // Fallback if stale socket failed
        QLocalServer::removeServer(kSocketName);
        server.listen(kSocketName);
    }

    JioDialerWindow win(startMinimized);
    QObject::connect(&server, &QLocalServer::newConnection, &win, [&]() {
        while (QLocalSocket* sock = server.nextPendingConnection()) {
            sock->waitForReadyRead(100);
            sock->close();
            sock->deleteLater();
            win.showAndRaise();
        }
    });

    return app.exec();
}
