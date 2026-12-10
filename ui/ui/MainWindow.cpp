/*
 * Bouya - main application window
 *
 * Copyright (C) 2026 Bouya contributors
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 2 of the License, or (at your option) any later
 * version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU General Public License for more
 * details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "ui/MainWindow.h"
#include "ui/ui_MainWindow.h"
#include "ui/SettingsDialog.h"
#include "ui/VFlashDialog.h"
#include "ui/RomManagerDialog.h"
#include "ui/SharedFolderDialog.h"
#include "ui/KeymapperDialog.h"
#include "ui/DropHelper.h"
#include "ui/ViewportWidget.h"

#include "core_bridge/QmpClient.h"
#include "display/FrameBuffer.h"
#include "app/LaunchSequence.h"
#include "input/GamepadMapper.h"
#include "keymapper/KeymapperEngine.h"
#include "keymapper/KeymapperOverlay.h"
#include "process/EmulatorRunner.h"
#include "tools/AdbClient.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHostAddress>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QStyle>
#include <QTcpSocket>
#include <QTimer>

#include <functional>
#include <memory>

namespace {

constexpr int kAdbPort = 5555;
constexpr int kAdbPollIntervalMs = 3000;

/**
 * Guest framebuffer mirroring.  The core writes one screenshot per request and
 * QMP round trips are serialised, so 30 Hz keeps latency low without flooding
 * the socket; the viewport drops any frame that misses its display slot.
 */
constexpr int kFrameIntervalMs = 33;
/** Consecutive capture failures before mirroring is given up. */
constexpr int kMaxFrameFailures = 3;

/** X11 key codes for the Android volume rocker. */
constexpr char kKeyVolumeUp[] = "volumeup";
constexpr char kKeyVolumeDown[] = "volumedown";

/** Android key codes sent by the quick-control navigation buttons. */
constexpr int kAndroidKeyBack = 4;
constexpr int kAndroidKeyHome = 3;
constexpr int kAndroidKeyRecents = 187;

/**
 * Qt 6.5 added a first-class single-shot connection.  Older releases fall
 * back to a normal connection; the affected handlers are idempotent.
 */
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
constexpr Qt::ConnectionType kSingleShot = Qt::SingleShotConnection;
#else
constexpr Qt::ConnectionType kSingleShot = Qt::AutoConnection;
#endif

/** Palette for the dark, minimal "gaming" theme. */
constexpr char kStyleSheet[] = R"(
QWidget {
    background-color: #14161a;
    color: #e6e8ec;
    font-family: "Inter", "Segoe UI", "Noto Sans", sans-serif;
    font-size: 13px;
}
QMainWindow, QDialog {
    background-color: #14161a;
}
#sidebar {
    background-color: #1b1e24;
    border-right: 1px solid #262a31;
}
#viewportFrame {
    background-color: #0f1114;
}
#screenFrame {
    background-color: #000000;
    border: 1px solid #262a31;
    border-radius: 10px;
}
#screenLabel {
    background: transparent;
    color: #5a626e;
    font-size: 14px;
}
#brandLabel {
    font-size: 19px;
    font-weight: 700;
    color: #f2f4f8;
}
#brandSubtitle {
    color: #7d8593;
    font-size: 11px;
}
#sectionLabel {
    color: #6c7480;
    font-size: 10px;
    font-weight: 700;
    letter-spacing: 1px;
    margin-top: 4px;
}
#dialogHeader {
    font-size: 17px;
    font-weight: 700;
    color: #f2f4f8;
}
#fieldLabel {
    color: #b9bfca;
}
#hintLabel {
    color: #6c7480;
    font-size: 11px;
}
#statusBarLabel {
    color: #8b93a1;
    font-size: 12px;
}
#statusLabel {
    color: #b9bfca;
}
#separator {
    color: #262a31;
    background-color: #262a31;
    max-height: 1px;
}
QPushButton {
    background-color: #23272f;
    border: 1px solid #2f343d;
    border-radius: 7px;
    padding: 8px 12px;
    color: #dfe3e9;
}
QPushButton:hover {
    background-color: #2b303a;
    border-color: #3a404b;
}
QPushButton:pressed {
    background-color: #1e222a;
}
QPushButton:disabled {
    background-color: #1a1d22;
    color: #565c66;
    border-color: #23272f;
}
#powerButton {
    background-color: #2f7d4f;
    border: 1px solid #37945c;
    color: #ffffff;
    font-weight: 600;
}
#powerButton:hover {
    background-color: #37945c;
}
#powerButton:pressed {
    background-color: #286843;
}
#powerButton:disabled {
    background-color: #1f3a2b;
    border-color: #27492f;
    color: #6f8b78;
}
#ghostButton {
    background-color: transparent;
    border: 1px solid #2f343d;
    color: #aeb5c0;
}
#ghostButton:hover {
    background-color: #23272f;
}
#statusDot {
    background-color: #5a626e;
    border-radius: 5px;
}
#statusDot[state="online"] {
    background-color: #3fb96a;
}
#statusDot[state="offline"] {
    background-color: #c0504d;
}
QGroupBox {
    border: 1px solid #262a31;
    border-radius: 8px;
    margin-top: 14px;
    padding-top: 10px;
    font-weight: 600;
    color: #cfd4dc;
}
QGroupBox::title {
    subcontrol-origin: margin;
    left: 12px;
    padding: 0 4px;
}
QSpinBox {
    background-color: #1b1e24;
    border: 1px solid #2f343d;
    border-radius: 6px;
    padding: 4px 8px;
    min-width: 84px;
}
QSpinBox:focus {
    border-color: #2f7d4f;
}
QSlider::groove:horizontal {
    height: 4px;
    background: #2a2f37;
    border-radius: 2px;
}
QSlider::handle:horizontal {
    background: #3fb96a;
    width: 14px;
    margin: -6px 0;
    border-radius: 7px;
}
QSlider::sub-page:horizontal {
    background: #2f7d4f;
    border-radius: 2px;
}
QCheckBox {
    spacing: 8px;
    color: #c4cad3;
}
QCheckBox::indicator {
    width: 15px;
    height: 15px;
    border-radius: 4px;
    border: 1px solid #3a404b;
    background-color: #1b1e24;
}
QCheckBox::indicator:checked {
    background-color: #2f7d4f;
    border-color: #37945c;
}
QStatusBar {
    background-color: #1b1e24;
    color: #8b93a1;
    border-top: 1px solid #262a31;
}
QToolTip {
    background-color: #23272f;
    color: #e6e8ec;
    border: 1px solid #2f343d;
}
)";

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , ui(new Ui::MainWindow)
{
    ui->setupUi(this);

    m_runner = new EmulatorRunner(this);
    m_qmp = new QmpClient(this);
    m_adb = new AdbClient(this);
    m_audio = new AudioOutput(this);
    m_sensors = new SensorBridge(this);

    // The viewport is a promoted custom widget hosting the keymapper overlay.
    m_viewport = qobject_cast<ViewportWidget *>(ui->screenFrame);
    m_keymapper = new KeymapperEngine(this);
    m_keymapper->setQmpClient(m_qmp);
    if (m_viewport) {
        m_viewport->setKeymapperEngine(m_keymapper);
        if (m_viewport->overlay())
            m_viewport->overlay()->setEngine(m_keymapper);
    }

    m_gamepad = new GamepadMapper(this);
    m_gamepad->setProfile(GamepadMapper::Profile::Ouya);
    connect(m_gamepad, &GamepadMapper::buttonChanged, this,
            [this](const QString &qcode, bool pressed) {
                if (m_qmp->isReady())
                    m_qmp->sendKeyEvent(qcode, pressed);
            });
    connect(m_gamepad, &GamepadMapper::touchpadMoved, this,
            [this](int x, int y) {
                if (!m_qmp->isReady())
                    return;
                if (m_gamepadTouchActive)
                    m_qmp->sendTouchMove(x, y);
                else {
                    m_qmp->sendTouchDown(x, y);
                    m_gamepadTouchActive = true;
                }
            });
    connect(m_gamepad, &GamepadMapper::touchpadReleased, this, [this]() {
        if (m_gamepadTouchActive && m_qmp->isReady())
            m_qmp->sendTouchUp();
        m_gamepadTouchActive = false;
    });
    connect(m_gamepad, &GamepadMapper::tiltChanged,
            this, &MainWindow::onGamepadTilt);

    m_launchSequence = new LaunchSequence(m_adb, this);
    connect(m_launchSequence, &LaunchSequence::stepStarted, this,
            [this](const QString &label) {
                appendLog(label);
                setStatusMessage(label);
            });
    connect(m_launchSequence, &LaunchSequence::logLine,
            this, &MainWindow::appendLog);
    connect(m_launchSequence, &LaunchSequence::finished, this,
            [this](bool ok, const QString &message) {
                appendLog(message);
                setStatusMessage(message);
                if (!ok)
                    showToast(message);
            });
    connect(m_adb, &AdbClient::outputLine, this, [this](const QString &line) {
        if (m_bootProbePending)
            m_bootProbeOutput += line + QLatin1Char('\n');
    });
    connect(m_adb, &AdbClient::finished, this, &MainWindow::onBootProbeFinished);

    m_adbTimer = new QTimer(this);
    m_adbTimer->setInterval(kAdbPollIntervalMs);
    connect(m_adbTimer, &QTimer::timeout, this, &MainWindow::pollAdbStatus);

    m_tiltTimer = new QTimer(this);
    m_tiltTimer->setInterval(16);
    connect(m_tiltTimer, &QTimer::timeout, this, &MainWindow::onTiltTick);

    m_displayTimer = new QTimer(this);
    m_displayTimer->setInterval(kFrameIntervalMs);
    connect(m_displayTimer, &QTimer::timeout, this, &MainWindow::onDisplayTick);

    setupTheme();
    setupConnections();

    // Restore persisted settings, then reflect them in the UI.
    QSettings settings;
    m_config.ramMb = settings.value(QStringLiteral("emulator/ramMb"), m_config.ramMb).toInt();
    m_config.cpuCores = settings.value(QStringLiteral("emulator/cpuCores"), m_config.cpuCores).toInt();
    m_config.diskImage = settings.value(QStringLiteral("emulator/diskImage")).toString();
    m_config.enableGpu = settings.value(QStringLiteral("emulator/enableGpu"), true).toBool();
    m_config.enableGl = settings.value(QStringLiteral("emulator/enableGl"), true).toBool();
    m_config.enableSound = settings.value(QStringLiteral("emulator/enableSound"), true).toBool();
    m_config.enableNetwork = settings.value(QStringLiteral("emulator/enableNetwork"), true).toBool();
    m_config.enableTablet = settings.value(QStringLiteral("emulator/enableTablet"), true).toBool();
    m_config.sharedFolderPath =
        settings.value(QStringLiteral("emulator/sharedFolder")).toString();

    m_runner->setConfig(m_config);

    // Restore the last keymapper profile, or the shipped default.
    loadKeymapForActiveGame();

    // Screen placeholder + live keymapper overlay wiring.
    if (m_viewport) {
        m_viewport->setPlaceholderText(
            tr("No signal\n\nPress “Power On” to start the emulator."));
    }

    setOrientation(Orientation::Portrait);
    applyStateToControls();
    updateAdbIndicator(false);

    m_adbTimer->start();
    pollAdbStatus();

    appendLog(tr("Bouya UI ready."));
    if (EmulatorRunner::resolveEmulatorPath(m_config.emulatorPath).isEmpty())
        appendLog(tr("Warning: bouya-core was not found. Build core/ or set the path in Settings."));
}

MainWindow::~MainWindow()
{
    delete ui;
}

void MainWindow::setupTheme()
{
    setStyleSheet(QString::fromUtf8(kStyleSheet));
}

void MainWindow::setupConnections()
{
    connect(ui->powerButton, &QPushButton::clicked,
            this, &MainWindow::onPowerClicked);
    connect(ui->shutdownButton, &QPushButton::clicked,
            this, &MainWindow::onShutdownClicked);
    connect(ui->resetButton, &QPushButton::clicked,
            this, &MainWindow::onResetClicked);
    connect(ui->volumeUpButton, &QPushButton::clicked,
            this, &MainWindow::onVolumeUpClicked);
    connect(ui->volumeDownButton, &QPushButton::clicked,
            this, &MainWindow::onVolumeDownClicked);
    connect(ui->rotateButton, &QPushButton::clicked,
            this, &MainWindow::onRotateClicked);
    connect(ui->orientationButton, &QPushButton::clicked,
            this, &MainWindow::onRotateClicked);
    connect(ui->settingsButton, &QPushButton::clicked,
            this, &MainWindow::onSettingsClicked);
    connect(ui->adbConnectButton, &QPushButton::clicked,
            this, &MainWindow::onAdbConnectClicked);
    connect(ui->vflashButton, &QPushButton::clicked,
            this, &MainWindow::onVFlashClicked);
    connect(ui->romManagerButton, &QPushButton::clicked,
            this, &MainWindow::onRomManagerClicked);

    // Quick controls.
    connect(ui->backButton, &QPushButton::clicked,
            this, &MainWindow::onBackClicked);
    connect(ui->homeButton, &QPushButton::clicked,
            this, &MainWindow::onHomeClicked);
    connect(ui->recentsButton, &QPushButton::clicked,
            this, &MainWindow::onRecentsClicked);
    connect(ui->screenshotButton, &QPushButton::clicked,
            this, &MainWindow::onScreenshotClicked);
    connect(ui->fullscreenButton, &QPushButton::toggled,
            this, &MainWindow::onFullscreenToggled);
    connect(ui->sharedFolderButton, &QPushButton::clicked,
            this, &MainWindow::onSharedFolderClicked);
    connect(ui->keymapperButton, &QPushButton::toggled,
            this, &MainWindow::onKeymapperToggled);

    if (m_viewport) {
        connect(m_viewport, &ViewportWidget::filesDropped,
                this, &MainWindow::onFilesDropped);
        // Mouse input feeds the keymapper's tap and crosshair mappings.
        // Mouse-as-finger: each contact phase becomes an mtt event on the
        // virtio-multitouch screen, which is what a swipe needs to look like.
        connect(m_viewport, &ViewportWidget::touchSwipeEvent, this,
                [this](const TouchSwipe::Event &event) {
                    if (!m_qmp->isReady())
                        return;
                    switch (event.phase) {
                    case TouchSwipe::Phase::Begin:
                        m_qmp->sendMultitouchBegin(event.slot, event.x, event.y);
                        break;
                    case TouchSwipe::Phase::Update:
                        m_qmp->sendMultitouchUpdate(event.slot, event.x, event.y);
                        break;
                    case TouchSwipe::Phase::End:
                        m_qmp->sendMultitouchEnd(event.slot);
                        break;
                    }
                });
        connect(m_viewport, &ViewportWidget::mousePressed, this,
                [this](const QString &button) {
                    if (m_keymapperEnabled)
                        m_keymapper->handleMousePress(button);
                });
        connect(m_viewport, &ViewportWidget::mouseReleased, this,
                [this](const QString &button) {
                    if (m_keymapperEnabled)
                        m_keymapper->handleMouseRelease(button);
                });
        connect(m_viewport, &ViewportWidget::mouseMoved, this,
                [this](int dx, int dy) {
                    if (m_keymapperEnabled && m_keymapper->isCrosshairActive())
                        m_keymapper->handleMouseMove(dx, dy);
                });
        if (KeymapperOverlay *overlay = m_viewport->overlay()) {
            connect(overlay, &KeymapperOverlay::statusMessage,
                    this, &MainWindow::setStatusMessage);
            connect(overlay, &KeymapperOverlay::keymapChanged, this,
                    [this](const Keymap &keymap) {
                        m_keymap = keymap;
                        m_keymapper->setKeymap(keymap);
                    });
        }
    }

    // ADB command output is surfaced in the status bar.
    connect(m_adb, &AdbClient::outputLine, this, [this](const QString &line) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty())
            appendLog(trimmed);
    });
    connect(m_adb, &AdbClient::failed, this, [this](const QString &message) {
        showToast(message);
    });

    connect(m_runner, &EmulatorRunner::stateChanged,
            this, &MainWindow::onRunnerStateChanged);
    connect(m_runner, &EmulatorRunner::errorOccurred,
            this, &MainWindow::onRunnerError);
    connect(m_runner, &EmulatorRunner::logLine,
            this, &MainWindow::onRunnerLog);

    connect(m_qmp, &QmpClient::connected,
            this, &MainWindow::onQmpConnected);
    connect(m_qmp, &QmpClient::errorOccurred,
            this, &MainWindow::onQmpError);
    connect(m_qmp, &QmpClient::replyReceived,
            this, &MainWindow::onQmpReply);
    connect(m_qmp, &QmpClient::commandRejected,
            this, &MainWindow::onQmpCommandRejected);
    connect(m_qmp, &QmpClient::disconnected, this, [this]() {
        appendLog(tr("QMP disconnected."));
    });

    if (m_viewport) {
        // Remote desktops (VNC, Xvfb, RDP) often cannot show the GL surface,
        // which leaves the viewport black even though frames are arriving.
        // The painter path blits into the widget and always shows up.
        if (qEnvironmentVariableIsSet("BOUYA_SOFTWARE_VIEWPORT"))
            m_viewport->setAcceleratedPresentationEnabled(false);
        connect(m_viewport, &ViewportWidget::presentationReady, this,
                [this](bool accelerated) {
                    appendLog(accelerated
                                  ? tr("Display: GPU-accelerated presentation.")
                                  : tr("Display: software presentation."));
                });
    }
}

void MainWindow::applyLaunchOptions(const LaunchOptions &options)
{
    m_launch = options;

    if (!options.profile.isEmpty()) {
        bool ok = false;
        const GamepadMapper::Profile profile =
            GamepadMapper::profileFromName(options.profile, &ok);
        if (ok && m_gamepad)
            m_gamepad->setProfile(profile);
        // The touch profiles own the mouse, so the keymapper steps aside.
        const bool touchProfile = profile == GamepadMapper::Profile::ClassicTouch;
        if (m_viewport)
            m_viewport->setTouchSwipeEnabled(touchProfile);
    }

    if (!options.diskPath.isEmpty())
        applyDiskImage(options.diskPath);
    if (!options.kernelPath.isEmpty() || !options.initrdPath.isEmpty()
        || !options.kernelArgs.isEmpty()) {
        m_config.kernel = options.kernelPath;
        m_config.initrd = options.initrdPath;
        m_config.append = options.kernelArgs;
        m_runner->setConfig(m_config);
        appendLog(tr("Direct boot: %1 %2").arg(options.kernelPath, options.kernelArgs));
    }
    if (!options.cdromPath.isEmpty()) {
        m_config.cdromImage = options.cdromPath;
        m_runner->setConfig(m_config);
        appendLog(tr("Boot CD: %1").arg(options.cdromPath));
    }
    if (options.softwareGpu) {
        // Android-x86 has no virgl driver, so its SurfaceFlinger aborts with
        // "no suitable EGLConfig found" on virtio-gpu; stdvga gives it a
        // working software EGL path.
        m_config.enableGpu = false;
        m_runner->setConfig(m_config);
        appendLog(tr("GPU: stdvga (software)"));
    }

    // Drive the toggle rather than the window directly so the toolbar button
    // and the sidebar state stay in step with the command line.
    if (options.fullscreen)
        ui->fullscreenButton->setChecked(true);

    if (!options.apkPath.isEmpty()) {
        // Resolve the package before boot so a bad APK fails immediately
        // instead of after a two-minute boot with nothing on screen.
        QString launchError;
        if (!m_launchSequence->prepare(options, &launchError)) {
            appendLog(tr("Launch: %1").arg(launchError));
            showToast(launchError);
            return;
        }
        appendLog(tr("Launch: %1 (%2)").arg(options.apkPath,
                                            m_launchSequence->packageName()));
        if (!m_bootTimer) {
            m_bootTimer = new QTimer(this);
            m_bootTimer->setInterval(2000);
            connect(m_bootTimer, &QTimer::timeout, this, &MainWindow::pollBootCompleted);
        }
        m_bootTimer->start();
        setStatusMessage(tr("Waiting for Android to boot…"));
    }

    // A boot image or a game on the command line means "start the console";
    // waiting for the user to press Power would defeat the point.
    if (!options.apkPath.isEmpty() || !options.diskPath.isEmpty()
        || !options.cdromPath.isEmpty() || !options.kernelPath.isEmpty()) {
        if (m_config.diskImage.isEmpty() && m_config.cdromImage.isEmpty()) {
            appendLog(tr("No boot image: pass --disk or --cdrom, or pick one in "
                         "Settings."));
        } else {
            QTimer::singleShot(0, this, &MainWindow::onPowerClicked);
        }
    }
}

void MainWindow::startGamepad()
{
    if (!m_gamepad)
        return;
    if (m_launch.noGamepad)
        return;
    if (m_joystick && m_joystick->isRunning())
        return;

    m_joystick = m_joystick ? m_joystick : new JoystickReader(this);
    if (!m_launch.joystick.isEmpty())
        m_joystick->setDevicePath(m_launch.joystick);

    QString error;
    if (!m_joystick->start(m_gamepad, &error)) {
        appendLog(tr("Gamepad: %1").arg(error));
        return;
    }
    appendLog(tr("Gamepad: reading %1").arg(m_joystick->devicePath()));
}

void MainWindow::stopGamepad()
{
    if (m_joystick)
        m_joystick->stop();
    if (m_gamepad)
        m_gamepad->releaseAll();
}

void MainWindow::onGamepadTilt(double rollDeg, double pitchDeg)
{
    if (m_sensors)
        m_sensors->setTilt(rollDeg, pitchDeg);
}

void MainWindow::onTiltTick()
{
    if (!m_sensors)
        return;
    const double dt = m_tiltClock.isValid() ? m_tiltClock.restart() / 1000.0 : 0.016;
    m_sensors->tick(dt);
}

void MainWindow::pollBootCompleted()
{
    if (!m_launchSequence || m_launch.apkPath.isEmpty()) {
        if (m_bootTimer)
            m_bootTimer->stop();
        return;
    }
    if (m_launchSequence->isRunning()) {
        // The install is under way; nothing left to poll for.
        if (m_bootTimer)
            m_bootTimer->stop();
        return;
    }
    if (m_bootProbePending || m_adb->isBusy())
        return;

    m_bootProbeOutput.clear();
    m_bootProbePending = true;
    if (!m_adb->run(AdbClient::shellArguments(
            QStringLiteral("getprop sys.boot_completed")))) {
        m_bootProbePending = false;
        appendLog(tr("adb is not available; cannot install the game."));
        if (m_bootTimer)
            m_bootTimer->stop();
    }
}

void MainWindow::onBootProbeFinished(bool success, int exitCode)
{
    if (!m_bootProbePending)
        return;
    m_bootProbePending = false;
    Q_UNUSED(exitCode);

    // adb itself fails while the guest has no adbd yet, and the property is
    // empty until the framework is up.  Both simply mean "not yet".
    if (!success || !m_bootProbeOutput.contains(QLatin1Char('1')))
        return;

    if (m_bootTimer)
        m_bootTimer->stop();
    appendLog(tr("Android is up; installing the game."));
    if (!m_launchSequence->start())
        appendLog(tr("Could not start the install sequence."));
}

void MainWindow::onPowerClicked()
{
    if (m_runner->isRunning()) {
        appendLog(tr("The emulator is already running."));
        return;
    }

    if (m_config.diskImage.isEmpty()) {
        const QString image = QFileDialog::getOpenFileName(
            this, tr("Select a disk image"), QDir::homePath(),
            tr("Disk images (*.img *.qcow2 *.raw);;All files (*)"));
        if (image.isEmpty())
            return;
        m_config.diskImage = image;
        m_runner->setConfig(m_config);
    }

    m_qmp->disconnectFromServer();

    // The core opens the audio FIFO and the sensor pipe as it starts, so both
    // must exist beforehand.
    if (m_config.enableSound && m_config.enableAudioOutput
        && m_runner->supportsWavAudio()) {
        if (m_audio->start(m_runner->audioFifoPath()))
            appendLog(m_audio->hasDevice()
                          ? tr("Audio: playing guest sound on the host device.")
                          : tr("Audio: no host output device, sound is muted."));
        else
            appendLog(tr("Audio: could not create the playback FIFO."));
    }
    if (m_config.enableSensors
        && m_runner->supportsDevice(QStringLiteral("virtserialport"))) {
        if (!m_sensors->start(m_runner->sensorPipePath()))
            appendLog(tr("Sensors: could not create the sensor pipe."));
    }

    if (!m_runner->start()) {
        appendLog(tr("Failed to launch the emulator."));
        m_audio->stop();
        m_sensors->stop();
        stopGamepad();
        return;
    }

    setStatusMessage(tr("Starting…"));

    // A console without its pad is useless; open it as soon as the guest runs.
    startGamepad();
    m_tiltClock.start();
    m_tiltTimer->start();
}

void MainWindow::onShutdownClicked()
{
    if (!m_runner->isRunning()) {
        appendLog(tr("Nothing to shut down."));
        return;
    }

    // Prefer a graceful ACPI shutdown; fall back to terminating the process.
    if (m_qmp->isReady())
        m_qmp->systemPowerdown();
    setStatusMessage(tr("Shutting down…"));

    // Give the guest a moment to power down before stopping the process.
    QTimer::singleShot(1500, this, [this]() {
        if (m_runner->isRunning())
            m_runner->stop();
    });
}

void MainWindow::onResetClicked()
{
    if (!m_runner->isRunning()) {
        appendLog(tr("Nothing to reset."));
        return;
    }

    if (m_qmp->isReady()) {
        m_qmp->reset();
        appendLog(tr("Reset requested through QMP."));
    } else {
        appendLog(tr("QMP not ready; restarting the emulator process."));
        m_runner->kill();
        m_qmp->disconnectFromServer();
        // Restart shortly after the old process has exited.
        QTimer::singleShot(600, this, [this]() { m_runner->start(); });
    }
}

void MainWindow::onVolumeUpClicked()
{
    if (!m_qmp->isReady()) {
        appendLog(tr("Volume control requires a running emulator."));
        return;
    }
    m_qmp->sendKey(QString::fromLatin1(kKeyVolumeUp), true);
    appendLog(tr("Volume up."));
}

void MainWindow::onVolumeDownClicked()
{
    if (!m_qmp->isReady()) {
        appendLog(tr("Volume control requires a running emulator."));
        return;
    }
    m_qmp->sendKey(QString::fromLatin1(kKeyVolumeDown), true);
    appendLog(tr("Volume down."));
}

void MainWindow::onRotateClicked()
{
    setOrientation(m_orientation == Orientation::Portrait
                       ? Orientation::Landscape
                       : Orientation::Portrait);
}

void MainWindow::onSettingsClicked()
{
    SettingsDialog dialog(this);
    dialog.setConfig(m_config);
    if (dialog.exec() != QDialog::Accepted)
        return;

    m_config = dialog.config();

    QSettings settings;
    settings.setValue(QStringLiteral("emulator/ramMb"), m_config.ramMb);
    settings.setValue(QStringLiteral("emulator/cpuCores"), m_config.cpuCores);
    settings.setValue(QStringLiteral("emulator/diskImage"), m_config.diskImage);
    settings.setValue(QStringLiteral("emulator/enableGpu"), m_config.enableGpu);
    settings.setValue(QStringLiteral("emulator/enableGl"), m_config.enableGl);
    settings.setValue(QStringLiteral("emulator/enableSound"), m_config.enableSound);
    settings.setValue(QStringLiteral("emulator/enableNetwork"), m_config.enableNetwork);
    settings.setValue(QStringLiteral("emulator/enableTablet"), m_config.enableTablet);

    m_runner->setConfig(m_config);
    appendLog(tr("Settings applied: %1 MB RAM, %2 CPU cores.")
                  .arg(m_config.ramMb)
                  .arg(m_config.cpuCores));

    if (m_runner->isRunning())
        appendLog(tr("Note: changes take effect after the next power-on."));
}

void MainWindow::onVFlashClicked()
{
    VFlashDialog dialog(this);
    dialog.setDefaultImagePath(m_config.diskImage);
    dialog.setPackagePath(m_lastFlashPackage);

    connect(&dialog, &VFlashDialog::flashCompleted, this,
            [this](const QString &image) {
                appendLog(tr("V-Flash finished for %1.").arg(image));
                // A flashed image may be a different file than the current one.
                applyDiskImage(image);
            });

    dialog.exec();
    // Remember the package so the next visit starts where we left off.
    m_lastFlashPackage = dialog.packagePath();
}

void MainWindow::onRomManagerClicked()
{
    RomManagerDialog dialog(this);
    if (!m_config.diskImage.isEmpty())
        dialog.setOutputPath(m_config.diskImage);

    connect(&dialog, &RomManagerDialog::imageReady,
            this, &MainWindow::onRomImageReady);

    dialog.exec();
}

void MainWindow::onBackClicked()
{
    if (!m_qmp->isReady()) {
        showToast(tr("Navigation requires a running emulator."));
        return;
    }
    m_qmp->sendAndroidKey(kAndroidKeyBack);
    showToast(tr("Back"));
}

void MainWindow::onHomeClicked()
{
    if (!m_qmp->isReady()) {
        showToast(tr("Navigation requires a running emulator."));
        return;
    }
    m_qmp->sendAndroidKey(kAndroidKeyHome);
    showToast(tr("Home"));
}

void MainWindow::onRecentsClicked()
{
    if (!m_qmp->isReady()) {
        showToast(tr("Navigation requires a running emulator."));
        return;
    }
    m_qmp->sendAndroidKey(kAndroidKeyRecents);
    showToast(tr("Recent apps"));
}

void MainWindow::onScreenshotClicked()
{
    if (m_adb->isBusy()) {
        showToast(tr("An ADB command is already running."));
        return;
    }

    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    QDir().mkpath(dir);
    const QString stamp =
        QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-hhmmss"));
    const QString target = QDir(dir).absoluteFilePath(
        QStringLiteral("bouya-%1.png").arg(stamp));

    connect(m_adb, &AdbClient::finished, this,
            [this, target](bool success, int) {
                if (success)
                    showToast(tr("Screenshot saved to %1").arg(target));
                else
                    showToast(tr("Screenshot failed."));
            },
            Qt::SingleShotConnection);

    if (!m_adb->captureScreenshot(target))
        showToast(tr("Could not start the screenshot."));
    else
        setStatusMessage(tr("Capturing screenshot…"));
}

void MainWindow::onFullscreenToggled(bool enabled)
{
    if (enabled)
        showFullScreen();
    else
        showNormal();
    appendLog(enabled ? tr("Fullscreen enabled.") : tr("Fullscreen disabled."));
}

void MainWindow::onSharedFolderClicked()
{
    SharedFolderDialog dialog(this);
    dialog.setFolderPath(m_config.sharedFolderPath.isEmpty()
                             ? SharedFolderDialog::defaultFolderPath()
                             : m_config.sharedFolderPath);
    dialog.setVirtfsEnabled(!m_config.sharedFolderPath.isEmpty());

    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString folder = dialog.folderPath();
    if (folder.isEmpty()) {
        showToast(tr("Choose a folder to share."));
        return;
    }

    QDir().mkpath(folder);
    m_config.sharedFolderPath = folder;
    m_runner->setConfig(m_config);

    QSettings settings;
    settings.setValue(QStringLiteral("emulator/sharedFolder"), folder);

    appendLog(tr("Shared folder set to %1.").arg(folder));

    if (dialog.adbSyncEnabled()) {
        if (!m_adbConnected) {
            showToast(tr("Shared folder saved. Start the emulator to sync."));
        } else {
            setStatusMessage(tr("Syncing shared folder…"));
            pushDirectory(folder, SharedFolderDialog::guestSyncTarget());
        }
    } else {
        showToast(tr("Shared folder saved — takes effect on next power-on."));
    }
}

void MainWindow::onKeymapperToggled(bool enabled)
{
    m_keymapperEnabled = enabled;
    m_keymapper->setEnabled(enabled);

    KeymapperOverlay *overlay = m_viewport ? m_viewport->overlay() : nullptr;

    if (!enabled) {
        if (overlay)
            overlay->setMappingMode(false);
        if (m_keymapperDialog)
            m_keymapperDialog->reject();
        appendLog(tr("Keymapper disabled."));
        return;
    }

    // The editor is modeless: tap points are placed by clicking the overlay
    // while the dialog is open, so the dialog must not block the viewport.
    if (overlay) {
        overlay->setKeymap(m_keymap);
        overlay->setMappingMode(true);
    }

    if (!m_keymapperDialog) {
        m_keymapperDialog = new KeymapperDialog(this);
        m_keymapperDialog->setKeymap(m_keymap);
        connect(m_keymapperDialog, &KeymapperDialog::keymapChanged, this,
                [this, overlay](const Keymap &keymap) {
                    m_keymap = keymap;
                    m_keymapper->setKeymap(keymap);
                    if (overlay)
                        overlay->setKeymap(keymap);
                });
        connect(m_keymapperDialog, &KeymapperDialog::armKeyChanged, this,
                [overlay](const QString &key) {
                    if (overlay)
                        overlay->setArmedKey(key);
                });
        connect(m_keymapperDialog, &KeymapperDialog::profileSaved, this,
                [this](const Keymap &keymap, const QString &path) {
                    m_keymap = keymap;
                    m_keymapper->setKeymap(keymap);
                    QSettings settings;
                    settings.setValue(QStringLiteral("keymapper/lastProfile"), path);
                    showToast(tr("Keymapper profile saved."));
                });
        connect(m_keymapperDialog, &QDialog::finished, this, [overlay]() {
            // Closing the editor returns the viewport to click-through play.
            // The keymapper itself stays active until the toolbar toggle is
            // switched off.
            if (overlay)
                overlay->setMappingMode(false);
        });
    }

    m_keymapperDialog->show();
    m_keymapperDialog->raise();
    m_keymapperDialog->activateWindow();

    appendLog(tr("Keymapper enabled."));
}

void MainWindow::onFilesDropped(const QStringList &paths)
{
    if (paths.isEmpty())
        return;

    m_dropQueue += paths;
    showToast(tr("Processing %n dropped file(s)…", "", paths.size()));
    processNextDrop();
}

void MainWindow::processNextDrop()
{
    if (m_dropQueue.isEmpty()) {
        m_dropInProgress = false;
        return;
    }
    if (m_dropInProgress)
        return;

    m_dropInProgress = true;
    const QString path = m_dropQueue.takeFirst();
    handleDroppedFile(path);

    // Advance once the current ADB command finishes; actions that do not use
    // ADB advance immediately.
    if (m_adb->isBusy()) {
        connect(m_adb, &AdbClient::finished, this,
                [this](bool, int) {
                    m_dropInProgress = false;
                    processNextDrop();
                },
                kSingleShot);
    } else {
        m_dropInProgress = false;
        if (!m_dropQueue.isEmpty())
            QTimer::singleShot(0, this, &MainWindow::processNextDrop);
    }
}

void MainWindow::handleDroppedFile(const QString &path)
{
    const QFileInfo info(path);
    if (!info.exists()) {
        showToast(tr("Dropped file no longer exists: %1").arg(path));
        return;
    }

    if (info.isDir()) {
        if (!m_adbConnected) {
            showToast(tr("Connect ADB before dropping a folder."));
            return;
        }
        pushDirectory(path, SharedFolderDialog::guestSyncTarget());
        return;
    }

    const DropAction action = classifyDrop(path);
    switch (action) {
    case DropAction::InstallApk:
        if (!m_adbConnected) {
            showToast(tr("Start the emulator to install %1.").arg(info.fileName()));
            return;
        }
        setStatusMessage(tr("Installing %1…").arg(info.fileName()));
        connect(m_adb, &AdbClient::finished, this,
                [this, name = info.fileName()](bool success, int) {
                    showToast(success
                                  ? tr("%1 installed.").arg(name)
                                  : tr("Failed to install %1.").arg(name));
                },
                Qt::SingleShotConnection);
        m_adb->installApk(path);
        break;

    case DropAction::FlashZip:
        // A flashable package is routed through V-Flash with it pre-selected.
        m_lastFlashPackage = path;
        appendLog(tr("Dropped package %1 — opening V-Flash.").arg(info.fileName()));
        onVFlashClicked();
        break;

    case DropAction::PushFile: {
        if (!m_adbConnected) {
            showToast(tr("Start the emulator to copy %1.").arg(info.fileName()));
            return;
        }
        const QString remote = dropDestination(path);
        setStatusMessage(tr("Copying %1 to the guest…").arg(info.fileName()));
        connect(m_adb, &AdbClient::finished, this,
                [this, name = info.fileName()](bool success, int) {
                    showToast(success
                                  ? tr("%1 copied to the guest.").arg(name)
                                  : tr("Failed to copy %1.").arg(name));
                },
                Qt::SingleShotConnection);
        m_adb->pushFile(path, remote);
        break;
    }

    case DropAction::Ignore:
        showToast(tr("Unsupported dropped file: %1").arg(info.fileName()));
        break;
    }
}

void MainWindow::pushDirectory(const QString &localDir, const QString &remoteDir)
{
    const QDir dir(localDir);
    if (!dir.exists()) {
        showToast(tr("Folder does not exist: %1").arg(localDir));
        return;
    }

    // Ensure the destination exists, then push the folder as a subtree.
    m_adb->pushFile(localDir, remoteDir);
    appendLog(tr("Syncing %1 → %2").arg(localDir, remoteDir));
}

void MainWindow::loadKeymapForActiveGame()
{
    QSettings settings;
    const QString lastProfile =
        settings.value(QStringLiteral("keymapper/lastProfile")).toString();

    QString path = lastProfile;
    if (path.isEmpty() || !QFileInfo(path).isFile())
        path = Keymap::defaultProfilePath();

    bool ok = false;
    if (QFileInfo(path).isFile())
        m_keymap = Keymap::load(path, &ok);
    if (!ok)
        m_keymap = Keymap();

    m_keymapper->setKeymap(m_keymap);
    if (m_viewport && m_viewport->overlay())
        m_viewport->overlay()->setKeymap(m_keymap);
}

void MainWindow::persistActiveKeymap()
{
    if (m_keymap.isEmpty())
        return;

    const QString stem = !m_keymap.packageName.isEmpty()
                             ? m_keymap.packageName
                             : QStringLiteral("default");
    const QString path = Keymap::profilePathFor(stem);
    QString error;
    if (m_keymap.save(path, &error))
        appendLog(tr("Keymapper profile saved to %1.").arg(path));
    else
        appendLog(tr("Could not save the keymapper profile: %1").arg(error));
}

void MainWindow::onRomImageReady(const QString &imagePath)
{
    appendLog(tr("ROM prepared: %1").arg(imagePath));
    applyDiskImage(imagePath);
    setStatusMessage(tr("ROM ready — press Power On."));
}

void MainWindow::applyDiskImage(const QString &imagePath)
{
    if (imagePath.isEmpty() || imagePath == m_config.diskImage)
        return;

    m_config.diskImage = imagePath;
    m_runner->setConfig(m_config);

    QSettings settings;
    settings.setValue(QStringLiteral("emulator/diskImage"), imagePath);

    appendLog(tr("Disk image set to %1.").arg(imagePath));
}

void MainWindow::onAdbConnectClicked()
{
    if (m_adbConnected) {
        appendLog(tr("ADB already reachable on port %1.").arg(kAdbPort));
        return;
    }

    setStatusMessage(tr("Probing ADB…"));
    // Force a fresh probe even if the periodic timer is between attempts.
    if (m_adbProbe && m_adbProbe->state() != QAbstractSocket::UnconnectedState)
        m_adbProbe->abort();
    pollAdbStatus();
}

void MainWindow::onRunnerStateChanged(EmulatorRunner::State state)
{
    applyStateToControls();

    switch (state) {
    case EmulatorRunner::State::Starting:
        setStatusMessage(tr("Starting…"));
        break;
    case EmulatorRunner::State::Running:
        setStatusMessage(tr("Running"));
        if (m_viewport)
            m_viewport->setPlaceholderText(
                tr("Guest running\n\n(display surface pending)"));
        // The core opens its QMP socket shortly after start; retry briefly.
        connectQmp();
        break;
    case EmulatorRunner::State::Stopping:
        setStatusMessage(tr("Stopping…"));
        break;
    case EmulatorRunner::State::Stopped:
        setStatusMessage(tr("Idle"));
        if (m_audio)
            m_audio->stop();
        if (m_sensors)
            m_sensors->stop();
        stopGamepad();
        m_tiltTimer->stop();
        stopDisplayCapture();
        if (m_viewport) {
            m_viewport->clearFrame();
            m_viewport->setPlaceholderText(
                tr("No signal\n\nPress “Power On” to start the emulator."));
        }
        disconnectQmp();
        break;
    }
}

void MainWindow::onRunnerError(const QString &message)
{
    appendLog(tr("Error: %1").arg(message));
    setStatusMessage(tr("Error"));
}

void MainWindow::onRunnerLog(const QString &line)
{
    appendLog(line);
}

void MainWindow::onQmpConnected()
{
    appendLog(tr("QMP connected."));
    setStatusMessage(tr("Running (QMP connected)"));
    startDisplayCapture();
}

void MainWindow::onQmpError(const QString &message)
{
    appendLog(tr("QMP: %1").arg(message));
}

void MainWindow::connectQmp()
{
    if (m_qmp->state() != QmpClient::State::Disconnected)
        return;

    const QString endpoint = m_runner->qmpEndpoint();
    if (endpoint.isEmpty()) {
        // Not started yet; retry once the runner has assigned an endpoint.
        QTimer::singleShot(300, this, &MainWindow::connectQmp);
        return;
    }

    // The socket file appears a moment after the process starts, so retry a
    // few times before giving up.
    auto attempts = std::make_shared<int>(0);
    auto tryConnect = std::make_shared<std::function<void()>>();
    *tryConnect = [this, endpoint, attempts, tryConnect]() {
        if (!m_runner->isRunning() || m_qmp->state() != QmpClient::State::Disconnected)
            return;
        if (QFile::exists(endpoint) || (*attempts)++ >= 10) {
            m_qmp->connectToServer(endpoint);
            return;
        }
        QTimer::singleShot(200, this, *tryConnect);
    };
    (*tryConnect)();
}

void MainWindow::disconnectQmp()
{
    m_qmp->disconnectFromServer();
    stopDisplayCapture();
}

void MainWindow::startDisplayCapture()
{
    if (!m_viewport)
        return;

    m_frameFailures = 0;
    m_framePending = false;
    m_frameRequestId = -1;

    // Preferred path: the core publishes frames into a shared file (-bouya-fb),
    // which works for software and virgl scanouts alike and needs no QMP round
    // trip per frame.
    m_useFrameBuffer = false;
    if (m_runner && m_runner->supportsFrameTransport()) {
        QString error;
        if (m_frameBuffer.attach(m_runner->frameBufferPath(), &error)) {
            m_useFrameBuffer = true;
            appendLog(tr("Display: shared-memory frame transport attached."));
        } else {
            appendLog(tr("Display: frame transport unavailable (%1).")
                          .arg(error));
        }
    }

    if (!m_useFrameBuffer && m_framePath.isEmpty()) {
        const QString dir =
            QStandardPaths::writableLocation(QStandardPaths::TempLocation);
        m_framePath = QDir(dir).filePath(
            QStringLiteral("bouya-frame-%1.ppm")
                .arg(QCoreApplication::applicationPid()));
    }

    if (!m_displayTimer->isActive())
        m_displayTimer->start();
}

void MainWindow::onDisplayTick()
{
    if (m_useFrameBuffer) {
        QImage frame;
        if (!m_frameBuffer.poll(&frame))
            return;
        if (++m_framesCaptured == 1) {
            appendLog(tr("Display: streaming the guest framebuffer."));
            if (m_frameBuffer.isAccelerated())
                appendLog(tr("Display: GPU-accelerated (virgl) scanout."));
        }
        if (m_viewport)
            m_viewport->setFrameImage(frame);
        return;
    }

    requestFrame();
}

void MainWindow::stopDisplayCapture()
{
    if (m_displayTimer)
        m_displayTimer->stop();
    m_framePending = false;
    m_frameRequestId = -1;
    m_useFrameBuffer = false;
    m_frameBuffer.detach();
    if (!m_framePath.isEmpty())
        QFile::remove(m_framePath);
}

void MainWindow::requestFrame()
{
    // One outstanding request at a time: screendump is synchronous inside the
    // core, and queueing them would stall the guest's main loop.
    if (!m_qmp->isReady() || m_framePending || m_framePath.isEmpty())
        return;

    m_frameRequestId = m_qmp->screendump(m_framePath);
    m_framePending = m_frameRequestId >= 0;
}

void MainWindow::onQmpReply(int id, const QJsonValue &result)
{
    Q_UNUSED(result)

    if (id != m_frameRequestId)
        return;

    m_frameRequestId = -1;
    m_framePending = false;

    QImage frame(m_framePath);
    QFile::remove(m_framePath);

    if (frame.isNull()) {
        noteFrameFailure();
        return;
    }

    m_frameFailures = 0;
    if (++m_framesCaptured == 1)
        appendLog(tr("Display: mirroring the guest framebuffer."));
    if (m_viewport)
        m_viewport->setFrameImage(frame);
}

void MainWindow::onQmpCommandRejected(int id, const QString &message)
{
    Q_UNUSED(message)

    // Only the polling loop is filtered here: a rejection is a normal outcome
    // on cores that cannot read back their scanout, so it is counted, not
    // logged.  Every other command is reported by onQmpError().
    if (id != m_frameRequestId)
        return;

    m_frameRequestId = -1;
    m_framePending = false;
    noteFrameFailure();
}

void MainWindow::noteFrameFailure()
{
    if (++m_frameFailures < kMaxFrameFailures)
        return;

    stopDisplayCapture();
    if (m_viewport)
        m_viewport->setPlaceholderText(
            tr("Guest display is not mirrorable\n\n"
               "The core is using an accelerated (virgl) scanout that cannot "
               "be read back.  Disable 3D acceleration in Settings to mirror "
               "the screen here."));
    appendLog(tr("Frame mirroring disabled: the core cannot export its "
                 "scanout."));
}

void MainWindow::setOrientation(Orientation orientation)
{
    m_orientation = orientation;
    ui->orientationButton->setText(orientation == Orientation::Portrait
                                       ? tr("Portrait")
                                       : tr("Landscape"));
    applyOrientation();
}

void MainWindow::applyOrientation()
{
    // Reshape the viewport so the black screen area matches the requested
    // aspect ratio; the layout keeps it centred.
    const bool portrait = m_orientation == Orientation::Portrait;
    ui->screenFrame->setMinimumSize(portrait ? QSize(270, 480) : QSize(480, 270));
    ui->screenFrame->setMaximumSize(portrait ? QSize(1080, 1920) : QSize(1920, 1080));
}

void MainWindow::updateAdbIndicator(bool connected)
{
    m_adbConnected = connected;
    applyStateToControls();
    ui->adbIndicator->setProperty("state",
                                  connected ? QStringLiteral("online")
                                            : QStringLiteral("offline"));
    // Re-evaluate the stylesheet so the property selector takes effect.
    ui->adbIndicator->style()->unpolish(ui->adbIndicator);
    ui->adbIndicator->style()->polish(ui->adbIndicator);

    ui->adbStatusLabel->setText(connected
                                    ? tr("ADB: connected (:%1)").arg(kAdbPort)
                                    : tr("ADB: offline"));
}

void MainWindow::pollAdbStatus()
{
    // A single persistent socket is reused for every probe.  Creating a new
    // socket per poll risks the deferred-delete racing the timeout below.
    if (!m_adbProbe) {
        m_adbProbe = new QTcpSocket(this);
        connect(m_adbProbe, &QTcpSocket::connected, this, [this]() {
            updateAdbIndicator(true);
        });
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        connect(m_adbProbe, &QTcpSocket::errorOccurred, this, [this]() {
            updateAdbIndicator(false);
        });
#else
        connect(m_adbProbe,
                QOverload<QAbstractSocket::SocketError>::of(&QTcpSocket::error),
                this, [this]() { updateAdbIndicator(false); });
#endif
    }

    // Never stack probes: a pending connect would otherwise be restarted
    // before it has a chance to resolve.
    if (m_adbProbe->state() != QAbstractSocket::UnconnectedState)
        return;

    m_adbProbe->connectToHost(QHostAddress::LocalHost, kAdbPort);
}

void MainWindow::applyStateToControls()
{
    const bool running = m_runner->isRunning();
    const bool qmpReady = m_qmp->isReady();

    ui->powerButton->setEnabled(!running);
    ui->shutdownButton->setEnabled(running);
    ui->resetButton->setEnabled(running);
    ui->volumeUpButton->setEnabled(qmpReady);
    ui->volumeDownButton->setEnabled(qmpReady);
    ui->backButton->setEnabled(qmpReady);
    ui->homeButton->setEnabled(qmpReady);
    ui->recentsButton->setEnabled(qmpReady);
    ui->screenshotButton->setEnabled(m_adbConnected);
}

void MainWindow::setStatusMessage(const QString &message)
{
    ui->statusBarLabel->setText(message);
    statusBar()->showMessage(message, 4000);
}

void MainWindow::showToast(const QString &message)
{
    // The status bar is the toast surface: a transient message plus the
    // persistent label so the last event stays readable.
    setStatusMessage(message);
    appendLog(message);
}

void MainWindow::keyPressEvent(QKeyEvent *event)
{
    // F11 toggles fullscreen regardless of the keymapper; Escape leaves it.
    if (event->key() == Qt::Key_F11) {
        ui->fullscreenButton->toggle();
        event->accept();
        return;
    }

    if (event->key() == Qt::Key_Escape && isFullScreen()) {
        ui->fullscreenButton->setChecked(false);
        event->accept();
        return;
    }

    if (m_keymapperEnabled) {
        const QString qcode = Keymap::qcodeForQtKey(event->key());
        if (!qcode.isEmpty() && m_keymapper->handleKeyPress(qcode)) {
            event->accept();
            return;
        }
    }

    QMainWindow::keyPressEvent(event);
}

void MainWindow::keyReleaseEvent(QKeyEvent *event)
{
    if (m_keymapperEnabled) {
        const QString qcode = Keymap::qcodeForQtKey(event->key());
        if (!qcode.isEmpty() && m_keymapper->handleKeyRelease(qcode)) {
            event->accept();
            return;
        }
    }

    QMainWindow::keyReleaseEvent(event);
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);

    if (event->type() != QEvent::WindowStateChange)
        return;

    // The window manager can leave fullscreen on its own (Alt+Tab, a WM
    // shortcut); keep the toggle, sidebar and status bar in step.
    const bool fullscreen = isFullScreen();
    if (ui->fullscreenButton->isChecked() != fullscreen)
        ui->fullscreenButton->setChecked(fullscreen);

    // Fullscreen means the guest picture and nothing else: no sidebar, no
    // status line and no viewport padding.
    ui->sidebar->setVisible(!fullscreen);
    ui->statusBarLabel->setVisible(!fullscreen);
    statusBar()->setVisible(!fullscreen);
    ui->viewportLayout->setContentsMargins(fullscreen ? 0 : 24, fullscreen ? 0 : 24,
                                          fullscreen ? 0 : 24, fullscreen ? 0 : 16);
}

void MainWindow::appendLog(const QString &line)
{
    // Console logging keeps the UI minimal; a future revision can route this
    // into an in-window log pane.
    qInfo("[Bouya] %s", qUtf8Printable(line));
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_runner->isRunning()) {
        const auto answer = QMessageBox::question(
            this, tr("Quit Bouya"),
            tr("The emulator is still running. Stop it and quit?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) {
            event->ignore();
            return;
        }

        if (m_qmp->isReady())
            m_qmp->quit();
        m_runner->stop(2000);
    }

    m_adbTimer->stop();

    // Keep the working keymap for the next session.
    persistActiveKeymap();

    event->accept();
}
