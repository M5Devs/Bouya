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

#ifndef BOUYA_GAMEPADMAPPER_H
#define BOUYA_GAMEPADMAPPER_H

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>

/**
 * Translates a Linux gamepad into the input a console game expects.
 *
 * QEMU exposes no generic HID gamepad, so the mapping goes through the
 * keyboard and touch screen the guest already has:
 *
 *   - face and shoulder buttons become qcodes (``o``, ``u``, ``y``, ``a``,
 *     ``q``, ``e``, ...) which the guest keylayout translates back into OUYA
 *     key codes;
 *   - the right stick drives a virtual touch pad, because many Android games
 *     only implement camera control through touch;
 *   - the left stick can feed the tilt sensor for racing games.
 *
 * The mapping is pure logic so it can be tested without a device: feed it
 * joystick events, read back the emitted qcodes and touch positions.
 */
class GamepadMapper : public QObject
{
    Q_OBJECT

public:
    enum class Profile {
        Ouya,          ///< OUYA pad: right stick is a touch pad.
        ClassicTouch,  ///< Left stick drags the screen, no buttons remapped.
        RacingTilt,    ///< Left stick feeds the tilt sensor.
    };

    explicit GamepadMapper(QObject *parent = nullptr);

    void setProfile(Profile profile);
    Profile profile() const { return m_profile; }

    /** Profile name for command lines and settings ("ouya", "classic-touch",
     *  "racing-tilt"). */
    static QString profileName(Profile profile);
    /** Parse a profile name; returns Ouya and sets *ok* to false when unknown. */
    static Profile profileFromName(const QString &name, bool *ok = nullptr);
    static QStringList profileNames();

    /** Deadzone applied to both sticks, in raw axis units. */
    void setDeadzone(int deadzone) { m_deadzone = qMax(0, deadzone); }
    int deadzone() const { return m_deadzone; }

    /**
     * OUYA button name for a Linux joystick button index ("O", "U", "Y", "A",
     * "L1", "R1", "L2", "R2", "L3", "R3", "START", "SELECT", "SYSTEM",
     * "DPAD_UP", ...).  Empty for an unknown index.
     */
    static QString ouyaButtonFor(int index);
    /** QEMU qcode for an OUYA button name, or empty when unmapped. */
    static QString qcodeForOuyaButton(const QString &button);

    /** Feed a button event.  Emits buttonChanged() for mapped buttons. */
    void handleButton(int index, bool pressed);
    /** Feed an axis event.  Emits touchpadMoved() or tiltChanged(). */
    void handleAxis(int index, int value);

    /** True while any mapped button is held. */
    bool isButtonHeld(const QString &qcode) const;
    /** Release every held button (device unplugged, focus lost). */
    void releaseAll();

signals:
    void buttonChanged(const QString &qcode, bool pressed);
    /** Touch pad position in QEMU's absolute range (0..0x7fff). */
    void touchpadMoved(int x, int y);
    /** Touch pad contact lifted. */
    void touchpadReleased();
    /** Tilt in degrees; positive roll tilts right, positive pitch tilts back. */
    void tiltChanged(double rollDeg, double pitchDeg);

private:
    int applyDeadzone(int value) const;

    Profile m_profile = Profile::Ouya;
    int m_deadzone = 4000;
    QList<QString> m_held;
    int m_touchX = 0x4000;
    int m_touchY = 0x4000;
    bool m_touchActive = false;
    double m_lastRoll = 0.0;
    double m_lastPitch = 0.0;
};

/**
 * Reads ``/dev/input/jsN`` and forwards parsed events to a GamepadMapper.
 *
 * The Linux joystick API is a stream of 8-byte ``js_event`` records, which is
 * simple enough to parse here rather than depend on SDL or evdev.  Bytes that
 * arrive split across reads are buffered until a whole record is available.
 */
class JoystickReader : public QObject
{
    Q_OBJECT

public:
    /** One decoded ``struct js_event``. */
    struct Event
    {
        quint32 time = 0;
        qint16 value = 0;
        quint8 type = 0;   ///< 1 = button, 2 = axis, 0x80 set = initial state.
        quint8 number = 0;
    };

    explicit JoystickReader(QObject *parent = nullptr);

    /** Path opened by start(), e.g. ``/dev/input/js0``. */
    void setDevicePath(const QString &path) { m_path = path; }
    QString devicePath() const { return m_path; }

    /** First readable ``/dev/input/js*``, or an empty string. */
    static QString defaultDevicePath();

    /** Parse as many complete records as *buffer* holds, consuming them. */
    static QList<Event> parse(QByteArray *buffer);

    /** Decode one 8-byte record. */
    static Event decode(const char *data);

    /**
     * Forward parsed events to *mapper*.  start() sets this itself; the setter
     * exists so callers (and tests) can feed bytes without a device.
     */
    void setMapper(GamepadMapper *mapper) { m_mapper = mapper; }

    /** Open the device and start forwarding events to *mapper*. */
    bool start(GamepadMapper *mapper, QString *error = nullptr);
    void stop();
    bool isRunning() const { return m_fd >= 0; }

    /** Feed raw bytes (used by the device and by tests). */
    void feed(const QByteArray &bytes);

signals:
    void buttonEvent(int index, bool pressed);
    void axisEvent(int index, int value);
    void errorOccurred(const QString &message);

private:
    void dispatch(const Event &event);

    QString m_path;
    int m_fd = -1;
    class QSocketNotifier *m_notifier = nullptr;
    QByteArray m_buffer;
    GamepadMapper *m_mapper = nullptr;
};

#endif // BOUYA_GAMEPADMAPPER_H
