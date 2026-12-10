/*
 * Bouya - console input tests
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

#include "app/ApkManifest.h"
#include "app/LaunchOptions.h"
#include "app/LaunchSequence.h"
#include "input/GamepadMapper.h"
#include "input/SensorBridge.h"
#include "input/TouchSwipe.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

// -- binary XML + ZIP builders -------------------------------------------
// A real APK holds a compiled manifest; the tests build the smallest valid
// document and archive so the parser runs against the real format.

void put16(QByteArray *out, quint16 value)
{
    out->append(char(value & 0xff));
    out->append(char((value >> 8) & 0xff));
}

void put32(QByteArray *out, quint32 value)
{
    for (int i = 0; i < 4; ++i)
        out->append(char((value >> (8 * i)) & 0xff));
}

void patch32(QByteArray *out, int offset, quint32 value)
{
    for (int i = 0; i < 4; ++i)
        (*out)[offset + i] = char((value >> (8 * i)) & 0xff);
}

QByteArray buildAxml(const QStringList &strings, int packageString)
{
    // String pool: UTF-8, no styles.
    QByteArray poolData;
    QList<quint32> offsets;
    for (const QString &text : strings) {
        offsets.append(quint32(poolData.size()));
        const QByteArray utf8 = text.toUtf8();
        poolData.append(char(utf8.size()));
        poolData.append(char(utf8.size()));
        poolData.append(utf8);
        poolData.append('\0');
    }
    while (poolData.size() % 4)
        poolData.append('\0');

    const int headerSize = 28;
    const int poolSize = headerSize + 4 * strings.size() + poolData.size();
    QByteArray pool;
    put16(&pool, 0x0001);                 // RES_STRING_POOL_TYPE
    put16(&pool, headerSize);
    put32(&pool, quint32(poolSize));
    put32(&pool, quint32(strings.size()));
    put32(&pool, 0);                      // styleCount
    put32(&pool, 0x100);                  // UTF8_FLAG
    put32(&pool, quint32(headerSize + 4 * strings.size()));
    put32(&pool, 0);                      // stylesStart
    for (quint32 offset : offsets)
        put32(&pool, offset);
    pool.append(poolData);

    // Start element <manifest package="...">.
    const int elementSize = 16 + 20 + 20;
    QByteArray element;
    put16(&element, 0x0102);              // RES_XML_START_ELEMENT_TYPE
    put16(&element, 16);
    put32(&element, quint32(elementSize));
    put32(&element, 1);                   // lineNumber
    put32(&element, 0xffffffff);          // comment
    put32(&element, 0xffffffff);          // ns
    put32(&element, 0);                   // name = "manifest"
    put16(&element, 20);                  // attributeStart
    put16(&element, 20);                  // attributeSize
    put16(&element, 1);                   // attributeCount
    put16(&element, 0);                   // idIndex
    put16(&element, 0);                   // classIndex
    put16(&element, 0);                   // styleIndex
    put32(&element, 0xffffffff);          // attribute ns
    put32(&element, 1);                   // attribute name = "package"
    put32(&element, quint32(packageString)); // raw value
    put16(&element, 8);                   // typed value size
    element.append('\0');                 // res0
    element.append(char(0x03));           // TYPE_STRING
    put32(&element, quint32(packageString));

    QByteArray document;
    put16(&document, 0x0003);             // RES_XML_TYPE
    put16(&document, 8);
    put32(&document, quint32(8 + pool.size() + element.size()));
    document.append(pool);
    document.append(element);
    return document;
}

QByteArray buildStoredZip(const QString &name, const QByteArray &data)
{
    const QByteArray entry = name.toUtf8();

    QByteArray local;
    put32(&local, 0x04034b50);
    put16(&local, 20);
    put16(&local, 0);
    put16(&local, 0);                     // stored
    put16(&local, 0);
    put16(&local, 0);
    put32(&local, 0);                     // crc (not verified by the reader)
    put32(&local, quint32(data.size()));
    put32(&local, quint32(data.size()));
    put16(&local, quint16(entry.size()));
    put16(&local, 0);
    local.append(entry);
    local.append(data);

    QByteArray central;
    put32(&central, 0x02014b50);
    put16(&central, 20);
    put16(&central, 20);
    put16(&central, 0);
    put16(&central, 0);
    put16(&central, 0);
    put16(&central, 0);
    put32(&central, 0);
    put32(&central, quint32(data.size()));
    put32(&central, quint32(data.size()));
    put16(&central, quint16(entry.size()));
    put16(&central, 0);
    put16(&central, 0);
    put16(&central, 0);
    put16(&central, 0);
    put32(&central, 0);
    put32(&central, 0);                   // local header offset
    central.append(entry);

    QByteArray eocd;
    put32(&eocd, 0x06054b50);
    put16(&eocd, 0);
    put16(&eocd, 0);
    put16(&eocd, 1);
    put16(&eocd, 1);
    put32(&eocd, quint32(central.size()));
    put32(&eocd, quint32(local.size()));
    put16(&eocd, 0);

    QByteArray archive = local;
    archive.append(central);
    archive.append(eocd);
    return archive;
}

QByteArray jsEvent(quint8 type, quint8 number, qint16 value)
{
    QByteArray record;
    put32(&record, 1234);
    put16(&record, quint16(value));
    record.append(char(type));
    record.append(char(number));
    return record;
}

} // namespace

/**
 * TouchSwipe, gamepad mapping, joystick parsing, tilt filtering, the command
 * line, the APK manifest reader and the launch plan.
 */
class TestInput : public QObject
{
    Q_OBJECT

private slots:
    // TouchSwipe
    void swipeNormalisesCorners();
    void swipeEmitsBeginUpdateEnd();
    void swipeCoalescesMovesButKeepsTheFinalPosition();
    void swipeIgnoresMovesWithoutContact();

    // GamepadMapper
    void ouyaButtonTable();
    void buttonPressEmitsQcode();
    void touchProfileLeavesButtonsAlone();
    void rightStickDrivesTouchPad();
    void racingProfileFeedsTilt();
    void deadzoneSuppressesSmallInput();
    void releaseAllLiftsEverything();

    // JoystickReader
    void parsesSplitRecords();
    void decodesRecordFields();
    void feedsTheMapper();

    // SensorBridge tilt
    void tiltApproachesTargetAndClamps();
    void tiltSmoothingIsConfigurable();

    // LaunchOptions
    void parsesAFullCommandLine();
    void bootsFromADiskOrAnIso();
    void rejectsBadOptions();
    void usageMentionsEveryOption();

    // ApkManifest
    void readsPackageFromStoredApk();
    void reportsMissingManifest();
    void rejectsNonZipData();

    // LaunchSequence
    void planInstallsWithGrantAndPushesObb();
    void obbDirectoryIsExpanded();
    void obbRemoteDirectoryIsPerPackage();
};

// ---------------------------------------------------------------------------
// TouchSwipe
// ---------------------------------------------------------------------------

void TestInput::swipeNormalisesCorners()
{
    const QSize size(1280, 720);
    QCOMPARE(TouchSwipe::normalise(QPoint(0, 0), size), QPoint(0, 0));
    QCOMPARE(TouchSwipe::normalise(QPoint(1279, 719), size),
             QPoint(0x7fff, 0x7fff));
    QCOMPARE(TouchSwipe::normalise(QPoint(-40, 5000), size).x(), 0);
    QCOMPARE(TouchSwipe::normalise(QPoint(99999, 99999), size),
             QPoint(0x7fff, 0x7fff));
    // A degenerate viewport must not divide by zero.
    QCOMPARE(TouchSwipe::normalise(QPoint(5, 5), QSize(0, 0)),
             QPoint(0x4000, 0x4000));
}

void TestInput::swipeEmitsBeginUpdateEnd()
{
    TouchSwipe swipe;
    swipe.setViewportSize(QSize(100, 100));
    swipe.setMaxRateHz(0);
    QSignalSpy spy(&swipe, &TouchSwipe::eventEmitted);

    QVERIFY(swipe.begin(QPoint(10, 20)));
    QVERIFY(swipe.move(QPoint(50, 50)));
    QVERIFY(swipe.end(QPoint(90, 99)));

    // begin, the drag update, the final position and the lift.
    QCOMPARE(spy.count(), 4);
    const auto begin = spy.at(0).at(0).value<TouchSwipe::Event>();
    const auto update = spy.at(1).at(0).value<TouchSwipe::Event>();
    const auto end = spy.at(3).at(0).value<TouchSwipe::Event>();
    QCOMPARE(begin.phase, TouchSwipe::Phase::Begin);
    QCOMPARE(update.phase, TouchSwipe::Phase::Update);
    QCOMPARE(update.x, int(50 * 0x7fff / 99));
    QCOMPARE(end.phase, TouchSwipe::Phase::End);
    QCOMPARE(end.x, int(90 * 0x7fff / 99));  // x = 90/99 of the range
    QCOMPARE(end.y, 0x7fff);
    QVERIFY(!swipe.isActive());
}

void TestInput::swipeCoalescesMovesButKeepsTheFinalPosition()
{
    TouchSwipe swipe;
    swipe.setViewportSize(QSize(100, 100));
    swipe.setMaxRateHz(1);   // one move per second
    QSignalSpy spy(&swipe, &TouchSwipe::eventEmitted);

    QVERIFY(swipe.begin(QPoint(0, 0)));
    // The first move is suppressed because begin() started the clock, and the
    // second one arrives inside the same window.
    swipe.move(QPoint(10, 10));
    swipe.move(QPoint(20, 20));
    const int duringDrag = spy.count();
    QVERIFY(swipe.end(QPoint(30, 30)));

    // The release still delivers the final position before lifting.
    QVERIFY(spy.count() >= duringDrag + 1);
    const auto last = spy.at(spy.count() - 1).at(0).value<TouchSwipe::Event>();
    QCOMPARE(last.phase, TouchSwipe::Phase::End);
    QCOMPARE(last.x, int(30 * 0x7fff / 99));
}

void TestInput::swipeIgnoresMovesWithoutContact()
{
    TouchSwipe swipe;
    swipe.setViewportSize(QSize(100, 100));
    QSignalSpy spy(&swipe, &TouchSwipe::eventEmitted);

    QVERIFY(!swipe.move(QPoint(1, 1)));
    QVERIFY(!swipe.end(QPoint(1, 1)));
    QCOMPARE(spy.count(), 0);
}

// ---------------------------------------------------------------------------
// GamepadMapper
// ---------------------------------------------------------------------------

void TestInput::ouyaButtonTable()
{
    QCOMPARE(GamepadMapper::ouyaButtonFor(0), QStringLiteral("A"));
    QCOMPARE(GamepadMapper::ouyaButtonFor(1), QStringLiteral("U"));
    QCOMPARE(GamepadMapper::ouyaButtonFor(2), QStringLiteral("Y"));
    QCOMPARE(GamepadMapper::ouyaButtonFor(3), QStringLiteral("O"));
    QCOMPARE(GamepadMapper::ouyaButtonFor(4), QStringLiteral("L1"));
    QCOMPARE(GamepadMapper::ouyaButtonFor(11), QStringLiteral("DPAD_UP"));
    QCOMPARE(GamepadMapper::ouyaButtonFor(99), QString());

    QCOMPARE(GamepadMapper::qcodeForOuyaButton(QStringLiteral("O")), QStringLiteral("o"));
    QCOMPARE(GamepadMapper::qcodeForOuyaButton(QStringLiteral("START")), QStringLiteral("return"));
    QCOMPARE(GamepadMapper::qcodeForOuyaButton(QStringLiteral("DPAD_LEFT")), QStringLiteral("left"));
    QCOMPARE(GamepadMapper::qcodeForOuyaButton(QStringLiteral("nope")), QString());
}

void TestInput::buttonPressEmitsQcode()
{
    GamepadMapper mapper;
    QSignalSpy spy(&mapper, &GamepadMapper::buttonChanged);

    mapper.handleButton(3, true);    // O
    mapper.handleButton(3, false);
    mapper.handleButton(3, false);   // duplicate release is ignored

    QCOMPARE(spy.count(), 2);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("o"));
    QCOMPARE(spy.at(0).at(1).toBool(), true);
    QCOMPARE(spy.at(1).at(1).toBool(), false);
    QVERIFY(!mapper.isButtonHeld(QStringLiteral("o")));
}

void TestInput::touchProfileLeavesButtonsAlone()
{
    GamepadMapper mapper;
    mapper.setProfile(GamepadMapper::Profile::ClassicTouch);
    QSignalSpy spy(&mapper, &GamepadMapper::buttonChanged);

    mapper.handleButton(3, true);
    QCOMPARE(spy.count(), 0);
}

void TestInput::rightStickDrivesTouchPad()
{
    GamepadMapper mapper;
    mapper.setDeadzone(1000);
    QSignalSpy moved(&mapper, &GamepadMapper::touchpadMoved);
    QSignalSpy released(&mapper, &GamepadMapper::touchpadReleased);

    mapper.handleAxis(2, 32767);   // full right
    QCOMPARE(moved.count(), 1);
    QCOMPARE(moved.at(0).at(0).toInt(), 0x7fff);

    mapper.handleAxis(2, 0);       // back to centre
    QCOMPARE(released.count(), 1);

    // The left stick must not move the touch pad in the OUYA profile.
    moved.clear();
    mapper.handleAxis(0, 32767);
    QCOMPARE(moved.count(), 0);
}

void TestInput::racingProfileFeedsTilt()
{
    GamepadMapper mapper;
    mapper.setProfile(GamepadMapper::Profile::RacingTilt);
    mapper.setDeadzone(0);
    QSignalSpy tilt(&mapper, &GamepadMapper::tiltChanged);

    mapper.handleAxis(0, 32767);   // full right roll
    QCOMPARE(tilt.count(), 1);
    QCOMPARE(tilt.at(0).at(0).toDouble(), 30.0);

    mapper.handleAxis(1, -16384);  // half back pitch
    QCOMPARE(tilt.count(), 2);
    QVERIFY(qAbs(tilt.at(1).at(1).toDouble() + 15.0) < 0.01);
}

void TestInput::deadzoneSuppressesSmallInput()
{
    GamepadMapper mapper;
    mapper.setDeadzone(8000);
    QSignalSpy moved(&mapper, &GamepadMapper::touchpadMoved);

    mapper.handleAxis(2, 4000);    // inside the deadzone
    QCOMPARE(moved.count(), 0);
    mapper.handleAxis(2, 12000);
    QCOMPARE(moved.count(), 1);
}

void TestInput::releaseAllLiftsEverything()
{
    GamepadMapper mapper;
    QSignalSpy buttons(&mapper, &GamepadMapper::buttonChanged);
    QSignalSpy released(&mapper, &GamepadMapper::touchpadReleased);

    mapper.handleButton(0, true);
    mapper.handleAxis(2, 20000);
    buttons.clear();

    mapper.releaseAll();
    QCOMPARE(buttons.count(), 1);
    QCOMPARE(buttons.at(0).at(0).toString(), QStringLiteral("a"));
    QCOMPARE(buttons.at(0).at(1).toBool(), false);
    QCOMPARE(released.count(), 1);
}

// ---------------------------------------------------------------------------
// JoystickReader
// ---------------------------------------------------------------------------

void TestInput::parsesSplitRecords()
{
    const QByteArray record = jsEvent(2, 0, -32767);
    QByteArray buffer = record.left(5);
    QVERIFY(JoystickReader::parse(&buffer).isEmpty());
    buffer.append(record.mid(5));
    const QList<JoystickReader::Event> events = JoystickReader::parse(&buffer);
    QCOMPARE(events.size(), 1);
    QCOMPARE(events.at(0).value, qint16(-32767));
    QVERIFY(buffer.isEmpty());
}

void TestInput::decodesRecordFields()
{
    const QByteArray record = jsEvent(0x82, 3, 1);
    const JoystickReader::Event event = JoystickReader::decode(record.constData());
    QCOMPARE(event.type, quint8(0x82));
    QCOMPARE(event.number, quint8(3));
    QCOMPARE(event.value, qint16(1));
}

void TestInput::feedsTheMapper()
{
    GamepadMapper mapper;
    JoystickReader reader;
    reader.setMapper(&mapper);
    QSignalSpy spy(&mapper, &GamepadMapper::buttonChanged);

    reader.feed(jsEvent(1, 0, 1));      // button 0 pressed
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("a"));

    reader.feed(jsEvent(1, 0, 0));      // released
    QCOMPARE(spy.count(), 2);
}

// ---------------------------------------------------------------------------
// SensorBridge tilt
// ---------------------------------------------------------------------------

void TestInput::tiltApproachesTargetAndClamps()
{
    SensorBridge bridge;   // no pipe: samples are dropped, the filter still runs
    bridge.setTilt(200.0, -30.0);   // roll is clamped to 90 degrees
    bridge.setTiltSmoothing(0.5);

    double previous = 0.0;
    for (int i = 0; i < 40; ++i) {
        bridge.tick(1.0 / 60.0);
        QVERIFY(bridge.tiltRoll() >= previous);
        QVERIFY(bridge.tiltRoll() <= 90.0 + 1e-6);
        previous = bridge.tiltRoll();
    }
    QVERIFY(qAbs(bridge.tiltRoll() - 90.0) < 0.5);
    QVERIFY(qAbs(bridge.tiltPitch() + 30.0) < 0.5);
}

void TestInput::tiltSmoothingIsConfigurable()
{
    SensorBridge fast;
    fast.setTiltSmoothing(1.0);
    fast.setTilt(40.0, 0.0);
    fast.tick(1.0 / 60.0);
    QCOMPARE(fast.tiltRoll(), 40.0);

    SensorBridge slow;
    slow.setTiltSmoothing(0.05);
    slow.setTilt(40.0, 0.0);
    slow.tick(1.0 / 60.0);
    QVERIFY(slow.tiltRoll() < 10.0);
    QVERIFY(slow.tiltRoll() > 0.0);
}

// ---------------------------------------------------------------------------
// LaunchOptions
// ---------------------------------------------------------------------------

void TestInput::parsesAFullCommandLine()
{
    QString error;
    const LaunchOptions options = LaunchOptions::parse(
        { QStringLiteral("--run"), QStringLiteral("/games/a.apk"),
          QStringLiteral("--obb"), QStringLiteral("/games/a.obb"),
          QStringLiteral("--profile"), QStringLiteral("racing-tilt"),
          QStringLiteral("--fullscreen"),
          QStringLiteral("--joystick"), QStringLiteral("/dev/input/js2") },
        &error);

    QVERIFY(error.isEmpty());
    QCOMPARE(options.apkPath, QStringLiteral("/games/a.apk"));
    QCOMPARE(options.obbPath, QStringLiteral("/games/a.obb"));
    QCOMPARE(options.profile, QStringLiteral("racing-tilt"));
    QCOMPARE(options.joystick, QStringLiteral("/dev/input/js2"));
    QVERIFY(options.fullscreen);
    QVERIFY(options.hasLaunch());
    QVERIFY(!options.isEmpty());
}

void TestInput::bootsFromADiskOrAnIso()
{
    QString error;
    LaunchOptions options = LaunchOptions::parse(
        { QStringLiteral("--disk"), QStringLiteral("/images/os.qcow2") }, &error);
    QVERIFY(error.isEmpty());
    QCOMPARE(options.diskPath, QStringLiteral("/images/os.qcow2"));
    QVERIFY(options.cdromPath.isEmpty());
    QVERIFY(!options.isEmpty());

    options = LaunchOptions::parse(
        { QStringLiteral("--cdrom"), QStringLiteral("/images/os.iso") }, &error);
    QVERIFY(error.isEmpty());
    QCOMPARE(options.cdromPath, QStringLiteral("/images/os.iso"));

    options = LaunchOptions::parse(
        { QStringLiteral("--kernel"), QStringLiteral("/b/kernel"),
          QStringLiteral("--initrd"), QStringLiteral("/b/initrd.img"),
          QStringLiteral("--append"), QStringLiteral("root=/dev/ram0") }, &error);
    QVERIFY(error.isEmpty());
    QCOMPARE(options.kernelPath, QStringLiteral("/b/kernel"));
    QCOMPARE(options.initrdPath, QStringLiteral("/b/initrd.img"));
    QCOMPARE(options.kernelArgs, QStringLiteral("root=/dev/ram0"));

    error.clear();
    LaunchOptions::parse({ QStringLiteral("--disk") }, &error);
    QVERIFY(error.contains(QStringLiteral("image path")));

    error.clear();
    options = LaunchOptions::parse({ QStringLiteral("--software-gpu") }, &error);
    QVERIFY(error.isEmpty());
    QVERIFY(options.softwareGpu);
}

void TestInput::rejectsBadOptions()
{
    QString error;
    LaunchOptions::parse({ QStringLiteral("--nope") }, &error);
    QVERIFY(error.contains(QStringLiteral("unknown option")));

    error.clear();
    LaunchOptions::parse({ QStringLiteral("--profile"), QStringLiteral("snes") }, &error);
    QVERIFY(error.contains(QStringLiteral("unknown profile")));

    error.clear();
    LaunchOptions::parse({ QStringLiteral("--run") }, &error);
    QVERIFY(error.contains(QStringLiteral("APK path")));
}

void TestInput::usageMentionsEveryOption()
{
    const QString usage = LaunchOptions::usage();
    for (const char *option : { "--run", "--obb", "--package", "--fullscreen",
                                "--profile", "--joystick", "--no-gamepad",
                                "--disk", "--cdrom", "--kernel", "--initrd",
                                "--append", "--software-gpu" }) {
        QVERIFY2(usage.contains(QLatin1String(option)), option);
    }
    QVERIFY(usage.contains(QStringLiteral("ouya")));
    QVERIFY(LaunchOptions::versionString().startsWith(QStringLiteral("bouya ")));
}

// ---------------------------------------------------------------------------
// ApkManifest
// ---------------------------------------------------------------------------

void TestInput::readsPackageFromStoredApk()
{
    const QString package = QStringLiteral("com.example.soulfjord");
    const QByteArray manifest = buildAxml(
        { QStringLiteral("manifest"), QStringLiteral("package"), package }, 2);
    const QByteArray apk = buildStoredZip(QStringLiteral("AndroidManifest.xml"), manifest);

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("game.apk"));
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(apk);
    }

    QString error;
    QCOMPARE(ApkManifest::packageName(path, &error), package);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(ApkManifest::packageFromBinaryXml(manifest), package);
}

void TestInput::reportsMissingManifest()
{
    const QByteArray apk = buildStoredZip(QStringLiteral("classes.dex"), QByteArray("dex"));
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("empty.apk"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(apk);
    file.close();

    QString error;
    QVERIFY(ApkManifest::packageName(path, &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestInput::rejectsNonZipData()
{
    QString error;
    QVERIFY(ApkManifest::readZipEntry(QByteArray("not a zip at all"), QStringLiteral("x"),
                                     &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("ZIP")));
}

// ---------------------------------------------------------------------------
// LaunchSequence
// ---------------------------------------------------------------------------

void TestInput::planInstallsWithGrantAndPushesObb()
{
    const QList<LaunchSequence::Step> steps = LaunchSequence::plan(
        QStringLiteral("/games/Soul Fjord.apk"),
        QStringLiteral("com.example.soulfjord"),
        { QStringLiteral("/games/main.42.com.example.soulfjord.obb") });

    QCOMPARE(steps.size(), 3);

    // Install: -r and -g, in that order, before the APK path.
    const QStringList install = steps.at(0).args;
    QVERIFY(install.contains(QStringLiteral("install")));
    QVERIFY(install.contains(QStringLiteral("-r")));
    QVERIFY(install.contains(QStringLiteral("-g")));
    QVERIFY(install.indexOf(QStringLiteral("-g"))
            < install.indexOf(QStringLiteral("/games/Soul Fjord.apk")));

    // OBB: pushed into the package's own directory, keeping the file name.
    const QStringList push = steps.at(1).args;
    QVERIFY(push.contains(QStringLiteral("push")));
    QCOMPARE(push.last(),
             QStringLiteral("/sdcard/Android/obb/com.example.soulfjord/"
                            "main.42.com.example.soulfjord.obb"));

    // Start: monkey launches the launcher activity without knowing its name.
    const QStringList start = steps.at(2).args;
    QCOMPARE(start.value(0), QStringLiteral("shell"));
    QCOMPARE(start.value(1), QStringLiteral("monkey"));
    QCOMPARE(start.value(3), QStringLiteral("com.example.soulfjord"));
    QVERIFY(start.contains(QStringLiteral("android.intent.category.LAUNCHER")));
}

void TestInput::obbDirectoryIsExpanded()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    for (const char *name : { "main.1.obb", "patch.1.obb" }) {
        QFile file(dir.filePath(QString::fromLatin1(name)));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("obb");
    }
    QFile stray(dir.filePath(QStringLiteral("readme.txt")));
    QVERIFY(stray.open(QIODevice::WriteOnly));
    stray.write("x");
    stray.close();

    const QStringList files = LaunchSequence::obbFiles(dir.path());
    QCOMPARE(files.size(), 3);   // every regular file is pushed
    QVERIFY(files.at(0).endsWith(QStringLiteral("main.1.obb")));
    QVERIFY(files.at(1).endsWith(QStringLiteral("patch.1.obb")));
    QVERIFY(files.at(2).endsWith(QStringLiteral("readme.txt")));

    QCOMPARE(LaunchSequence::obbFiles(QString()), QStringList());
}

void TestInput::obbRemoteDirectoryIsPerPackage()
{
    QCOMPARE(LaunchSequence::obbRemoteDirectory(QStringLiteral("tv.ouya.game")),
             QStringLiteral("/sdcard/Android/obb/tv.ouya.game"));
}

QTEST_GUILESS_MAIN(TestInput)
#include "test_input.moc"
