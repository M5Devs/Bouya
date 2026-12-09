/*
 * Bouya - gamepad to guest input mapping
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

#include "input/GamepadMapper.h"

#include <QFile>
#include <QSocketNotifier>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

namespace {

struct ButtonMapping
{
    const char *ouya;
    const char *qcode;
};

// Linux joystick button numbering for the common Xbox-style layout, which is
// what every OUYA-compatible USB pad reports.
constexpr ButtonMapping kButtons[] = {
    { "A", "a" },           // 0  bottom face
    { "U", "u" },           // 1  right face
    { "Y", "y" },           // 2  left face
    { "O", "o" },           // 3  top face
    { "L1", "q" },          // 4
    { "R1", "e" },          // 5
    { "SELECT", "sysrq" },  // 6  maps to Android's app-switch key
    { "START", "return" },  // 7
    { "SYSTEM", "home" },   // 8  guide button
    { "L3", "f" },          // 9  left stick click
    { "R3", "v" },          // 10 right stick click
    { "DPAD_UP", "up" },    // 11
    { "DPAD_DOWN", "down" },// 12
    { "DPAD_LEFT", "left" },// 13
    { "DPAD_RIGHT", "right" }, // 14
};

constexpr int kAxisMax = 0x7fff;
constexpr int kCenter = 0x4000;

// Trigger axes: Linux reports them as a signed axis on most pads and as an
// unsigned one on a few, so a press is anything past half travel either way.
constexpr int kTriggerPressThreshold = 16384;

int axisToAbsolute(int value, int deadzone)
{
    // Rescale [deadzone..32767] onto [0x4000..0x7fff] so the stick reaches the
    // screen edge at full deflection and stays centred inside the deadzone.
    const int span = kAxisMax - deadzone;
    if (span <= 0)
        return kCenter;
    if (value > deadzone)
        return kCenter + int(qint64(value - deadzone) * (kAxisMax - kCenter) / span);
    if (value < -deadzone)
        return kCenter - int(qint64(-value - deadzone) * (kAxisMax - kCenter) / span);
    return kCenter;
}

} // namespace

GamepadMapper::GamepadMapper(QObject *parent)
    : QObject(parent)
{
}

void GamepadMapper::setProfile(Profile profile)
{
    if (m_profile == profile)
        return;
    releaseAll();
    m_profile = profile;
}

QString GamepadMapper::profileName(Profile profile)
{
    switch (profile) {
    case Profile::ClassicTouch:
        return QStringLiteral("classic-touch");
    case Profile::RacingTilt:
        return QStringLiteral("racing-tilt");
    case Profile::Ouya:
        break;
    }
    return QStringLiteral("ouya");
}

GamepadMapper::Profile GamepadMapper::profileFromName(const QString &name, bool *ok)
{
    const QString key = name.trimmed().toLower();
    if (ok)
        *ok = true;
    if (key.isEmpty() || key == QLatin1String("ouya") || key == QLatin1String("console"))
        return Profile::Ouya;
    if (key == QLatin1String("classic-touch") || key == QLatin1String("classic")
        || key == QLatin1String("touch"))
        return Profile::ClassicTouch;
    if (key == QLatin1String("racing-tilt") || key == QLatin1String("racing")
        || key == QLatin1String("tilt"))
        return Profile::RacingTilt;
    if (ok)
        *ok = false;
    return Profile::Ouya;
}

QStringList GamepadMapper::profileNames()
{
    return { QStringLiteral("ouya"), QStringLiteral("classic-touch"),
             QStringLiteral("racing-tilt") };
}

QString GamepadMapper::ouyaButtonFor(int index)
{
    if (index < 0 || index >= int(sizeof(kButtons) / sizeof(kButtons[0])))
        return QString();
    return QString::fromLatin1(kButtons[index].ouya);
}

QString GamepadMapper::qcodeForOuyaButton(const QString &button)
{
    for (const ButtonMapping &mapping : kButtons) {
        if (button.compare(QString::fromLatin1(mapping.ouya), Qt::CaseInsensitive) == 0)
            return QString::fromLatin1(mapping.qcode);
    }
    return QString();
}

void GamepadMapper::handleButton(int index, bool pressed)
{
    // Buttons are only remapped for the OUYA profile; the touch profiles leave
    // the keyboard alone so the keymapper keeps working.
    if (m_profile != Profile::Ouya)
        return;

    const QString qcode = qcodeForOuyaButton(ouyaButtonFor(index));
    if (qcode.isEmpty())
        return;

    if (pressed) {
        if (m_held.contains(qcode))
            return;
        m_held.append(qcode);
    } else {
        if (!m_held.removeOne(qcode))
            return;
    }
    emit buttonChanged(qcode, pressed);
}

int GamepadMapper::applyDeadzone(int value) const
{
    return qAbs(value) <= m_deadzone ? 0 : value;
}

void GamepadMapper::handleAxis(int index, int value)
{
    switch (index) {
    case 0: // left stick X
    case 1: // left stick Y
    {
        const int v = applyDeadzone(value);
        if (m_profile == Profile::RacingTilt) {
            // 30 degrees of travel is enough for a steering wheel; more makes
            // the car impossible to keep straight.
            const double angle = 30.0 * double(v) / double(kAxisMax);
            if (index == 0)
                m_lastRoll = angle;
            else
                m_lastPitch = angle;
            emit tiltChanged(m_lastRoll, m_lastPitch);
        } else if (m_profile == Profile::ClassicTouch) {
            if (index == 0)
                m_touchX = axisToAbsolute(v, m_deadzone);
            else
                m_touchY = axisToAbsolute(v, m_deadzone);
            if (v != 0)
                m_touchActive = true;
            emit touchpadMoved(m_touchX, m_touchY);
            if (v == 0 && !m_touchActive)
                emit touchpadReleased();
        }
        return;
    }
    case 2: // right stick X
    case 3: // right stick Y
    {
        if (m_profile != Profile::Ouya)
            return;
        const int v = applyDeadzone(value);
        if (index == 2)
            m_touchX = axisToAbsolute(v, m_deadzone);
        else
            m_touchY = axisToAbsolute(v, m_deadzone);

        const bool moving = (m_touchX != kCenter || m_touchY != kCenter);
        if (moving) {
            m_touchActive = true;
            emit touchpadMoved(m_touchX, m_touchY);
        } else if (m_touchActive) {
            m_touchActive = false;
            emit touchpadReleased();
        }
        return;
    }
    case 4: // left trigger
    case 5: // right trigger
    {
        if (m_profile != Profile::Ouya)
            return;
        const bool pressed = value > kTriggerPressThreshold
                             || value < -kTriggerPressThreshold;
        const QString qcode = index == 4 ? QStringLiteral("1") : QStringLiteral("3");
        const bool wasHeld = m_held.contains(qcode);
        if (pressed == wasHeld)
            return;
        if (pressed)
            m_held.append(qcode);
        else
            m_held.removeOne(qcode);
        emit buttonChanged(qcode, pressed);
        return;
    }
    default:
        return;
    }
}

bool GamepadMapper::isButtonHeld(const QString &qcode) const
{
    return m_held.contains(qcode);
}

void GamepadMapper::releaseAll()
{
    const QList<QString> held = m_held;
    m_held.clear();
    for (const QString &qcode : held)
        emit buttonChanged(qcode, false);
    if (m_touchActive) {
        m_touchActive = false;
        emit touchpadReleased();
    }
    m_touchX = m_touchY = kCenter;
}

// ---------------------------------------------------------------------------
// JoystickReader
// ---------------------------------------------------------------------------

JoystickReader::JoystickReader(QObject *parent)
    : QObject(parent)
{
}

QString JoystickReader::defaultDevicePath()
{
    for (int i = 0; i < 4; ++i) {
        const QString path = QStringLiteral("/dev/input/js%1").arg(i);
        if (QFile::exists(path))
            return path;
    }
    return QString();
}

JoystickReader::Event JoystickReader::decode(const char *data)
{
    // struct js_event is packed on every Linux ABI: u32 time, s16 value,
    // u8 type, u8 number.
    Event event;
    quint32 time = 0;
    quint16 value = 0;
    std::memcpy(&time, data, sizeof(time));
    std::memcpy(&value, data + 4, sizeof(value));
    event.time = time;
    event.value = static_cast<qint16>(value);
    event.type = static_cast<quint8>(data[6]);
    event.number = static_cast<quint8>(data[7]);
    return event;
}

QList<JoystickReader::Event> JoystickReader::parse(QByteArray *buffer)
{
    QList<Event> events;
    constexpr int kRecordSize = 8;
    while (buffer->size() >= kRecordSize) {
        events.append(decode(buffer->constData()));
        buffer->remove(0, kRecordSize);
    }
    return events;
}

void JoystickReader::dispatch(const Event &event)
{
    // The high bit marks the initial-state dump the kernel sends on open; the
    // payload is the same, so it is applied like any other event.
    const quint8 kind = event.type & 0x7f;

    if (kind == 1) {
        emit buttonEvent(event.number, event.value != 0);
        if (m_mapper)
            m_mapper->handleButton(event.number, event.value != 0);
    } else if (kind == 2) {
        emit axisEvent(event.number, event.value);
        if (m_mapper)
            m_mapper->handleAxis(event.number, event.value);
    }
}

void JoystickReader::feed(const QByteArray &bytes)
{
    m_buffer.append(bytes);
    const QList<Event> events = parse(&m_buffer);
    for (const Event &event : events)
        dispatch(event);
}

bool JoystickReader::start(GamepadMapper *mapper, QString *error)
{
    stop();
    m_mapper = mapper;
    const QString path = m_path.isEmpty() ? defaultDevicePath() : m_path;
    if (path.isEmpty()) {
        if (error)
            *error = QStringLiteral("no /dev/input/js* device found");
        return false;
    }

    m_fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NONBLOCK);
    if (m_fd < 0) {
        if (error) {
            *error = QStringLiteral("cannot open %1: %2")
                         .arg(path, QString::fromLocal8Bit(std::strerror(errno)));
        }
        m_fd = -1;
        return false;
    }

    m_path = path;
    m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, [this]() {
        char buf[8 * 32];
        const ssize_t got = ::read(m_fd, buf, sizeof(buf));
        if (got <= 0) {
            if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                return;
            emit errorOccurred(QStringLiteral("gamepad disconnected"));
            stop();
            return;
        }
        feed(QByteArray(buf, int(got)));
    });
    return true;
}

void JoystickReader::stop()
{
    delete m_notifier;
    m_notifier = nullptr;
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_buffer.clear();
    m_mapper = nullptr;
}
