// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "CarSound.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTimer>

#include <cerrno>
#include <cstring>

#include <fcntl.h>
#include <unistd.h>

namespace {
const char kSink[] = "coachman";
const QString kNullSink = QStringLiteral("sink.null"); // where Sailfish's policy puts what must not be heard
constexpr int kAgainMs = 3000;
constexpr int kMaxMoves = 12; // in kMovesMs; then something else insists on the stream
constexpr int kMovesMs = 10000;

QString prop(const pa_proplist *list, const char *key)
{
    return QString::fromUtf8(pa_proplist_gets(list, key));
}

// Calls, alerts and Sailfish's own tones stay on the phone. Taking a call-state tone (cstone)
// as a call ended was followed at once by PulseAudio going down on a Callback, so Sailfish's
// tones and its short format probes are left where Sailfish puts them.
bool staysOnPhone(const QString &role, const QString &group)
{
    static const QSet<QString> roles{QStringLiteral("phone"), QStringLiteral("event"), QStringLiteral("alarm"),
                                     QStringLiteral("ringtone"), QStringLiteral("indicator-tone"),
                                     QStringLiteral("feedback"), QStringLiteral("notification"),
                                     QStringLiteral("format-probe")};
    static const QSet<QString> groups{
        QStringLiteral("call"),        QStringLiteral("cscall"),    QStringLiteral("ipcall"),
        QStringLiteral("ringtone"),    QStringLiteral("alarm"),     QStringLiteral("event"),
        QStringLiteral("systemsound"), QStringLiteral("inputsound"), QStringLiteral("feedback"),
        QStringLiteral("notification"), QStringLiteral("voicemail"), QStringLiteral("nonsilent"),
        QStringLiteral("cstone"),      QStringLiteral("probesink")};
    return roles.contains(role) || groups.contains(group);
}

bool isCall(const QString &role, const QString &group)
{
    return role == QLatin1String("phone") || group == QLatin1String("call") || group == QLatin1String("cscall")
           || group == QLatin1String("ipcall");
}
} // namespace

CarSound::CarSound(QObject *parent) : QObject(parent), m_later(new QTimer(this)), m_again(new QTimer(this))
{
    m_later->setSingleShot(true);
    connect(m_later, &QTimer::timeout, this, &CarSound::stop);
    m_again->setSingleShot(true);
    m_again->setInterval(kAgainMs);
    connect(m_again, &QTimer::timeout, this, &CarSound::open);
}

CarSound::~CarSound()
{
    stop();
}

void CarSound::say(const QString &line)
{
    QMetaObject::invokeMethod(this, "logLine", Qt::QueuedConnection, Q_ARG(QString, line));
}

void CarSound::start(int sampleRate, int channels)
{
    m_later->stop();
    if (m_wanted && sampleRate == m_rate && channels == m_channels)
        return;
    stop();
    m_rate = sampleRate;
    m_channels = channels;
    m_wanted = true;
    m_caught = 0;
    open();
}

void CarSound::stopLater(int ms)
{
    if (m_wanted)
        m_later->start(ms);
}

void CarSound::stop()
{
    m_later->stop();
    m_again->stop();
    m_wanted = false;
    close();
}

void CarSound::open()
{
    if (!m_wanted || m_loop)
        return;
    ++m_generation;
    m_unloaded = false;
    m_loop = pa_threaded_mainloop_new();
    m_context = pa_context_new(pa_threaded_mainloop_get_api(m_loop), "Coachman");
    pa_context_set_state_callback(
        m_context, [](pa_context *, void *self) { static_cast<CarSound *>(self)->onContextState(); }, this);
    if (pa_context_connect(m_context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0
        || pa_threaded_mainloop_start(m_loop) < 0) {
        emit logLine(QStringLiteral("Sound: no connection to PulseAudio: ")
                     + QString::fromUtf8(pa_strerror(pa_context_errno(m_context))));
        close();
        m_again->start();
        noteDown();
    }
}

void CarSound::close()
{
    if (!m_loop)
        return;
    pa_threaded_mainloop_lock(m_loop);
    pa_context_set_subscribe_callback(m_context, nullptr, nullptr);
    bool wait = false;
    if (pa_context_get_state(m_context) == PA_CONTEXT_READY) {
        // PulseAudio does these in this order. Streams still there when the output goes would
        // land on the default one, which on Sailfish is the silent sink.null.
        for (auto it = m_streams.constBegin(); it != m_streams.constEnd(); ++it)
            if (it->moves > 0)
                done(pa_context_move_sink_input_by_name(m_context, it.key(), homeFor(it->home).toUtf8().constData(),
                                                        nullptr, nullptr));
        if (m_module != PA_INVALID_INDEX) {
            done(pa_context_unload_module(
                m_context, m_module,
                [](pa_context *, int, void *self) { static_cast<CarSound *>(self)->m_unloaded = true; }, this));
            wait = true;
        }
    }
    // Leaving before they arrive would lose them.
    for (int i = 0; wait && !m_unloaded && i < 100 && pa_context_get_state(m_context) == PA_CONTEXT_READY; ++i) {
        pa_threaded_mainloop_unlock(m_loop);
        ::usleep(10000);
        pa_threaded_mainloop_lock(m_loop);
    }
    pa_context_set_state_callback(m_context, nullptr, nullptr);
    pa_context_disconnect(m_context);
    pa_threaded_mainloop_unlock(m_loop);
    pa_threaded_mainloop_stop(m_loop);
    pa_context_unref(m_context);
    pa_threaded_mainloop_free(m_loop);
    m_context = nullptr;
    m_loop = nullptr;
    m_module = m_sink = PA_INVALID_INDEX;
    m_sinks.clear();
    m_streams.clear();
    ++m_generation;

    if (m_notifier) {
        m_notifier->setEnabled(false);
        m_notifier->deleteLater(); // it may be what brought us here
        m_notifier = nullptr;
    }
    if (m_fd >= 0)
        ::close(m_fd);
    m_fd = -1;
}

void CarSound::onPipe(int generation, const QString &path)
{
    if (generation != m_generation || m_fd >= 0)
        return;
    m_fd = ::open(path.toLocal8Bit().constData(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (m_fd < 0) {
        emit logLine(QStringLiteral("Sound: cannot read %1: %2").arg(path, QString::fromLocal8Bit(strerror(errno))));
        stop();
        return;
    }
    m_notifier = new QSocketNotifier(m_fd, QSocketNotifier::Read, this);
    connect(m_notifier, &QSocketNotifier::activated, this, [this] { readPipe(); });
    m_downCount = 0;
}

void CarSound::readPipe()
{
    char buf[65536];
    const ssize_t n = ::read(m_fd, buf, sizeof buf);
    if (n > 0)
        emit pcm(QByteArray(buf, int(n)));
    else if (n == 0 && m_notifier)
        m_notifier->setEnabled(false); // PulseAudio is gone; onLost() follows
}

void CarSound::onLost(int generation)
{
    if (generation != m_generation || !m_loop)
        return;
    close();
    if (m_wanted) {
        m_again->start();
        noteDown();
    }
}

// PulseAudio went away. Sailfish starts it again by itself, but after a few quick failures in
// a row systemd stops trying, and then every app stays silent until the phone restarts. So
// after three failed tries in a row Coachman asks systemd (the user's own, no root needed) to
// clear that and start it, at most once a minute and three times per session.
void CarSound::noteDown()
{
    if (++m_downCount < 3 || m_restarts >= 3 || (m_lastRestart.isValid() && m_lastRestart.elapsed() < 60000))
        return;
    ++m_restarts;
    m_lastRestart.start();
    m_downCount = 0;
    emit logLine(QStringLiteral("Sound: PulseAudio stays down; asking Sailfish to start it again"));
    const QString unit = QStringLiteral("pulseaudio.service");
    auto call = [](const char *method) {
        return QDBusMessage::createMethodCall(QStringLiteral("org.freedesktop.systemd1"),
                                              QStringLiteral("/org/freedesktop/systemd1"),
                                              QStringLiteral("org.freedesktop.systemd1.Manager"), QLatin1String(method));
    };
    QDBusConnection bus = QDBusConnection::sessionBus();
    bus.call(call("ResetFailedUnit") << unit, QDBus::NoBlock); // delivered before the start below
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call("StartUnit") << unit << QStringLiteral("replace"), 10000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this](QDBusPendingCallWatcher *w) {
        QDBusPendingReply<> reply = *w;
        if (reply.isError())
            emit logLine(QStringLiteral("Sound: could not start PulseAudio again: ") + reply.error().message());
        else
            emit logLine(QStringLiteral("Sound: Sailfish started PulseAudio again"));
        w->deleteLater();
    });
}

// ---- on PulseAudio's thread ----

void CarSound::done(pa_operation *op)
{
    if (op)
        pa_operation_unref(op);
}

void CarSound::onContextState()
{
    switch (pa_context_get_state(m_context)) {
    case PA_CONTEXT_READY:
        done(pa_context_get_sink_info_by_name(
            m_context, kSink,
            [](pa_context *, const pa_sink_info *info, int eol, void *self) {
                if (eol > 0)
                    return;
                static_cast<CarSound *>(self)->reuseOrLoad(eol < 0 ? nullptr : info);
            },
            this));
        break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        say(QStringLiteral("Sound: lost PulseAudio: ") + QString::fromUtf8(pa_strerror(pa_context_errno(m_context))));
        QMetaObject::invokeMethod(this, "onLost", Qt::QueuedConnection, Q_ARG(int, m_generation));
        break;
    default:
        break;
    }
}

// An output left behind by a Coachman that did not get to clean up.
void CarSound::reuseOrLoad(const pa_sink_info *info)
{
    if (info && info->owner_module != PA_INVALID_INDEX) {
        if (int(info->sample_spec.rate) == m_rate && int(info->sample_spec.channels) == m_channels
            && info->sample_spec.format == PA_SAMPLE_S16LE) {
            m_module = info->owner_module;
            follow();
            return;
        }
        done(pa_context_unload_module(m_context, info->owner_module, nullptr, nullptr));
    }
    load();
}

void CarSound::load()
{
    const QString path = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/coachman-sound");
    const QString args = QStringLiteral("sink_name=%1 file=%2 format=s16le rate=%3 channels=%4 "
                                        "use_system_clock_for_timing=yes sink_properties=device.description=Coachman")
                             .arg(QLatin1String(kSink), path).arg(m_rate).arg(m_channels);
    done(pa_context_load_module(
        m_context, "module-pipe-sink", args.toUtf8().constData(),
        [](pa_context *c, uint32_t index, void *p) {
            auto *self = static_cast<CarSound *>(p);
            if (index == PA_INVALID_INDEX) {
                self->say(QStringLiteral("Sound: PulseAudio will not make an output for the car: ")
                          + QString::fromUtf8(pa_strerror(pa_context_errno(c))));
                return;
            }
            self->m_module = index;
            self->follow();
        },
        this));
}

void CarSound::follow()
{
    pa_context_set_subscribe_callback(
        m_context,
        [](pa_context *, pa_subscription_event_type_t type, uint32_t index, void *p) {
            auto *self = static_cast<CarSound *>(p);
            const int what = type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
            const int how = type & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
            if (what == PA_SUBSCRIPTION_EVENT_SINK) {
                if (how == PA_SUBSCRIPTION_EVENT_REMOVE)
                    self->m_sinks.remove(index);
                else if (how == PA_SUBSCRIPTION_EVENT_NEW)
                    self->list();
            } else if (what == PA_SUBSCRIPTION_EVENT_SINK_INPUT) {
                if (how == PA_SUBSCRIPTION_EVENT_REMOVE) {
                    const bool wasCall = self->m_streams.value(index).call;
                    self->m_streams.remove(index);
                    if (wasCall && !self->callActive())
                        self->list(); // the music Sailfish held back during the call comes to the car
                } else
                    self->done(pa_context_get_sink_input_info(
                        self->m_context, index,
                        [](pa_context *, const pa_sink_input_info *info, int eol, void *p) {
                            if (eol == 0 && info)
                                static_cast<CarSound *>(p)->consider(*info);
                        },
                        p));
            }
        },
        this);
    done(pa_context_subscribe(m_context,
                              pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SINK_INPUT),
                              nullptr, nullptr));
    list();
    const QString path = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) + QStringLiteral("/coachman-sound");
    QMetaObject::invokeMethod(this, "onPipe", Qt::QueuedConnection, Q_ARG(int, m_generation), Q_ARG(QString, path));
    say(QStringLiteral("Sound: ready to send the phone's music to the car"));
}

void CarSound::list()
{
    done(pa_context_get_sink_info_list(
        m_context,
        [](pa_context *, const pa_sink_info *info, int eol, void *p) {
            auto *self = static_cast<CarSound *>(p);
            if (eol != 0 || !info)
                return;
            self->m_sinks.insert(info->index, QString::fromUtf8(info->name));
            if (info->owner_module == self->m_module)
                self->m_sink = info->index;
        },
        this));
    done(pa_context_get_sink_input_info_list(
        m_context,
        [](pa_context *, const pa_sink_input_info *info, int eol, void *p) {
            if (eol == 0 && info)
                static_cast<CarSound *>(p)->consider(*info);
        },
        this));
}

void CarSound::consider(const pa_sink_input_info &info)
{
    if (m_sink == PA_INVALID_INDEX || info.sink == PA_INVALID_INDEX)
        return; // the list is on its way, or it is being moved right now
    const QString where = m_sinks.value(info.sink);
    const bool isNew = !m_streams.contains(info.index);
    Stream &s = m_streams[info.index];
    if (isNew) {
        const QString role = prop(info.proplist, PA_PROP_MEDIA_ROLE);
        const QString group = prop(info.proplist, "policy.group");
        s.name = prop(info.proplist, PA_PROP_APPLICATION_NAME);
        if (s.name.isEmpty())
            s.name = QString::fromUtf8(info.name);
        s.leave = staysOnPhone(role, group);
        s.call = isCall(role, group);
        const int volume = info.has_volume ? qRound(pa_cvolume_avg(&info.volume) * 100.0 / PA_VOLUME_NORM) : 100;
        say(QStringLiteral("Sound: the phone plays \"%1\" (%2) on %3; role %4, group %5, volume %6%%7%8")
                .arg(s.name, prop(info.proplist, PA_PROP_APPLICATION_PROCESS_BINARY), where, role, group)
                .arg(volume)
                .arg(info.mute ? QStringLiteral(", muted") : QString(),
                     s.leave ? QStringLiteral("; stays on the phone") : QString()));
    }
    if (info.sink == m_sink)
        s.moves = qMax(1, s.moves); // so that it goes home in the end, if an earlier run brought it here
    if (s.leave || info.sink == m_sink)
        return;
    if (where == kNullSink) {
        if (callActive())
            return; // Sailfish mutes the music during a call; we hear when it ends
        // Not a call: once the car's hands-free link is up, Sailfish counts the car as the
        // output and sends music nowhere, as hands-free cannot carry it. The car hears it here.
        if (!s.fromNull) {
            s.fromNull = true;
            say(QStringLiteral("Sound: Sailfish sent \"%1\" to its silent output and no call is on; taking it to the car")
                    .arg(s.name));
        }
    }
    s.home = where;
    if (!s.since.isValid() || s.since.elapsed() > kMovesMs) {
        s.since.start();
        s.moves = 0;
    }
    if (++s.moves > kMaxMoves) {
        s.leave = true;
        say(QStringLiteral("Sound: something keeps taking \"%1\" back to %2; leaving it there").arg(s.name, where));
        return;
    }
    struct Move
    {
        CarSound *self;
        QString name;
        bool first;
    };
    done(pa_context_move_sink_input_by_index(
        m_context, info.index, m_sink,
        [](pa_context *c, int ok, void *p) {
            auto *move = static_cast<Move *>(p);
            if (!ok)
                move->self->say(QStringLiteral("Sound: cannot take \"%1\" to the car: %2")
                                    .arg(move->name, QString::fromUtf8(pa_strerror(pa_context_errno(c)))));
            else if (move->first)
                QMetaObject::invokeMethod(move->self, "onCaught", Qt::QueuedConnection);
            delete move;
        },
        new Move{this, s.name, isNew}));
}

bool CarSound::callActive() const
{
    for (const Stream &s : m_streams)
        if (s.call)
            return true;
    return false;
}

QString CarSound::homeFor(const QString &wanted) const
{
    QString any;
    for (const QString &name : m_sinks) {
        if (name == wanted)
            return name;
        if (name == QLatin1String(kSink) || name == kNullSink)
            continue;
        if (any.isEmpty() || name.startsWith(QLatin1String("sink.primary")))
            any = name;
    }
    return any.isEmpty() ? wanted : any;
}
