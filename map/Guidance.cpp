// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "Guidance.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include <QStringList>

namespace {
// Spoken phrases are translatable (context "Guidance"); the English source is the
// default. The %n forms use the target language's plural rules.
QString tr(const char *text) { return QCoreApplication::translate("Guidance", text); }
QString trn(const char *text, int n) { return QCoreApplication::translate("Guidance", text, nullptr, n); }
} // namespace

QString Guidance::spokenDistance(double metres, bool miles)
{
    if (!miles) {
        if (metres < 950) {
            const int m = metres < 100 ? qMax(1, qRound(metres / 10)) * 10 : qRound(metres / 50) * 50;
            return trn("%n meters", m);
        }
        const int halves = qRound(metres / 500.0); // nearest half kilometre
        const int whole = halves / 2;
        if (halves % 2)
            return tr("%1 and a half kilometers").arg(whole);
        return trn("%n kilometers", whole);
    }
    const double feet = metres * 3.28084, mi = metres / 1609.344;
    if (feet < 1000)
        return trn("%n feet", feet < 100 ? 50 : qRound(feet / 100) * 100);
    if (mi < 0.375)
        return tr("a quarter mile");
    if (mi < 0.625)
        return tr("half a mile");
    if (mi < 0.875)
        return tr("three quarters of a mile");
    if (mi < 1.25)
        return tr("1 mile");
    if (mi < 1.75)
        return tr("one and a half miles");
    return trn("%n miles", qRound(mi));
}

QString Guidance::spokenRoad(const QString &road)
{
    static const QHash<QString, QString> words{
        {"US", "U S"}, {"I", "I"}, {"SR", "State Road"}, {"CR", "County Road"}, {"FM", "F M"},
        {"AL", "Alabama"}, {"AZ", "Arizona"}, {"AR", "Arkansas"}, {"CA", "California"}, {"CO", "Colorado"},
        {"CT", "Connecticut"}, {"DE", "Delaware"}, {"FL", "Florida"}, {"GA", "Georgia"}, {"ID", "Idaho"},
        {"IL", "Illinois"}, {"IN", "Indiana"}, {"IA", "Iowa"}, {"KS", "Kansas"}, {"KY", "Kentucky"},
        {"LA", "Louisiana"}, {"ME", "Maine"}, {"MD", "Maryland"}, {"MA", "Massachusetts"}, {"MI", "Michigan"},
        {"MN", "Minnesota"}, {"MS", "Mississippi"}, {"MO", "Missouri"}, {"MT", "Montana"}, {"NE", "Nebraska"},
        {"NV", "Nevada"}, {"NH", "New Hampshire"}, {"NJ", "New Jersey"}, {"NM", "New Mexico"}, {"NY", "New York"},
        {"NC", "North Carolina"}, {"ND", "North Dakota"}, {"OH", "Ohio"}, {"OK", "Oklahoma"}, {"OR", "Oregon"},
        {"PA", "Pennsylvania"}, {"RI", "Rhode Island"}, {"SC", "South Carolina"}, {"SD", "South Dakota"},
        {"TN", "Tennessee"}, {"TX", "Texas"}, {"UT", "Utah"}, {"VT", "Vermont"}, {"VA", "Virginia"},
        {"WA", "Washington"}, {"WV", "West Virginia"}, {"WI", "Wisconsin"}, {"WY", "Wyoming"}};
    static const QHash<QString, QString> short_{
        {"N", "North"}, {"S", "South"}, {"E", "East"}, {"W", "West"}, {"NE", "Northeast"}, {"NW", "Northwest"},
        {"SE", "Southeast"}, {"SW", "Southwest"}, {"St", "Street"}, {"Ave", "Avenue"}, {"Rd", "Road"},
        {"Dr", "Drive"}, {"Blvd", "Boulevard"}, {"Ln", "Lane"}, {"Hwy", "Highway"}, {"Pkwy", "Parkway"}};
    static const QRegularExpression number(QStringLiteral("^\\d+[A-Z]?$"));
    QStringList parts = road.split(QLatin1Char(' '), QString::SkipEmptyParts);
    for (int i = 0; i < parts.size(); ++i) {
        const QString plain = QString(parts[i]).remove(QLatin1Char('.'));
        // "FL 289" is a road's number; "NE 5th Street" is not Nebraska's.
        if (i + 1 < parts.size() && number.match(parts[i + 1]).hasMatch() && words.contains(plain))
            parts[i] = words.value(plain);
        else if (short_.contains(plain) && !(plain == QLatin1String("St") && i == 0)) // St. Mary
            parts[i] = short_.value(plain);
    }
    return parts.join(QLatin1Char(' '));
}

namespace {
QString spoken(const RouteStep &s, const QString &destination, bool sayStreets)
{
    if (s.turn == RouteStep::Turn::Arrive)
        return s.stop ? tr("arrive at your stop")
                      : destination.isEmpty() ? tr("arrive at your destination")
                                              : tr("arrive at %1").arg(Guidance::spokenRoad(destination));
    QString text = sayStreets ? s.text : s.textPlain;
    if (sayStreets && !s.road.isEmpty())
        text.replace(s.road, Guidance::spokenRoad(s.road));
    return text.left(1).toLower() + text.mid(1);
}

QString lanes(const RouteStep &s) // "use the left 2 lanes to "
{
    const int n = s.lanes.size();
    int good = 0, first = -1, last = -1;
    for (int i = 0; i < n; ++i)
        if (s.lanes[i].good) {
            ++good;
            last = i;
            if (first < 0)
                first = i;
        }
    if (n < 3 || good == 0 || good == n || last - first + 1 != good)
        return QString();
    const QString count = trn("%n lanes", good);
    if (first == 0)
        return tr("use the left %1 to ").arg(count);
    if (last == n - 1)
        return tr("use the right %1 to ").arg(count);
    return good == 1 && n % 2 && first == n / 2 ? tr("use the middle lane to ") : QString();
}
} // namespace

void Guidance::start(const QString &destination, bool rerouted)
{
    m_destination = destination;
    m_greet = !rerouted;
    m_step = -1;
    m_said = 0;
}

QString Guidance::update(const RouteFollower &f, double speed, bool miles, bool sayStreets)
{
    const RouteStep *step = f.next();
    if (!step)
        return QString();
    const double left = f.metresToNext();
    if (step->start != m_step) {
        const bool first = m_step < 0;
        m_step = step->start;
        m_said = 0;
        if (first && m_greet) {
            m_greet = false;
            const QString dist = spokenDistance(left, miles);
            const QString what = spoken(*step, m_destination, sayStreets);
            const QString whatCap = what.left(1).toUpper() + what.mid(1);
            if (m_destination.isEmpty()) {
                if (left > 150)
                    return tr("Starting route. In %1, %2.").arg(dist, what);
                m_said = 3;
                return tr("Starting route. %1.").arg(whatCap);
            }
            const QString dest = spokenRoad(m_destination);
            if (left > 150)
                return tr("Starting route to %1. In %2, %3.").arg(dest, dist, what);
            m_said = 3;
            return tr("Starting route to %1. %2.").arg(dest, whatCap);
        }
        if (!first && left > 2500)
            return tr("Continue for %1.").arg(spokenDistance(left, miles));
    }

    speed = qMax(speed, 6.0);
    const double at = qBound(25.0, speed * 4.5, 160.0);  // enough to say it and still turn
    const double near = qBound(150.0, speed * 17, 650.0);
    const double far = miles ? 1690 : 2050;
    const int stage = left <= at ? 3 : left <= near ? 2 : left <= far && speed > 19 ? 1 : 0;
    if (stage <= m_said)
        return QString();
    m_said = stage;
    if (stage == 3 && step->turn == RouteStep::Turn::Arrive && !step->stop)
        return QString(); // "You have arrived" follows

    const QString what = spoken(*step, m_destination, sayStreets);
    QString text;
    if (stage == 3)
        text = what.left(1).toUpper() + what.mid(1);
    else
        text = tr("In %1, %2%3").arg(spokenDistance(left, miles), stage == 2 ? lanes(*step) : QString(), what);
    const RouteStep *after = f.next(1);
    if (stage >= 2 && after && after->start - step->start < qMax(120.0, speed * 9))
        text += tr(", then %1").arg(spoken(*after, m_destination, sayStreets));
    return text + QLatin1Char('.');
}
