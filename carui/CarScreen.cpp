// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "CarScreen.h"

#include "VoiceQuery.h"

#include <QDateTime>
#include <QFontMetricsF>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QRegularExpression>
#include <QTimer>

#include <cmath>

namespace {
const QColor kText(0xf5, 0xf7, 0xfa);
const QColor kDim(0xa3, 0xaf, 0xc2);
const QColor kFaint(0x5b, 0x66, 0x78);
const QColor kPanel(0x1d, 0x26, 0x35);
const QColor kPressed(0x35, 0x44, 0x5c);
const QColor kInk(0x14, 0x1a, 0x25);

const QColor kCard(0x16, 0x1b, 0x24, 238);
const QColor kBanner(0x06, 0x4a, 0x74, 245);
const QColor kGreen(0x6f, 0xd0, 0x7c);
const QColor kRed(0xff, 0x8a, 0x80);
const QString kKeys = QStringLiteral("1234567890qwertyuiopasdfghjkl'zxcvbnm-&.");
const QString kPad = QStringLiteral("123456789*0#"); // the dial pad, row by row
const QString kAbc = QStringLiteral("qwertzuiopasdfghjklyxcvbnm"); // Phone search keyboard, rows of 10/9/7

QString clockText(qint64 ms)
{
    const qint64 s = ms / 1000;
    const QString mmss = QStringLiteral("%1:%2").arg(s / 60 % 60, s >= 3600 ? 2 : 1, 10, QLatin1Char('0'))
                             .arg(s % 60, 2, 10, QLatin1Char('0'));
    return s >= 3600 ? QStringLiteral("%1:").arg(s / 3600) + mmss : mmss;
}

QString timeOfDay(const QTime &t)
{
    const QLocale locale = QLocale::system();
    QString format = locale.timeFormat(QLocale::ShortFormat);
    format.remove(QStringLiteral(":ss"));
    return locale.toString(t, format);
}

// The weekday with the day and month in the locale's own order: "Sunday, December 27",
// but "neděle, 27. prosince" in Czech. Taken from the locale's long date format with the
// year (and its leftover separators) stripped, so each language keeps its own wording.
QString longDate(const QLocale &locale, const QDate &date)
{
    QString fmt = locale.dateFormat(QLocale::LongFormat);
    fmt.remove(QRegularExpression(QStringLiteral("\\s*'?y+'?\\s*")));       // the year
    fmt.remove(QRegularExpression(QStringLiteral("^[\\s,./\\-]+|[\\s,./\\-]+$"))); // dangling commas/dots
    if (!fmt.contains(QStringLiteral("ddd"))) // unless this locale's long form already names the weekday
        fmt = QStringLiteral("dddd, ") + fmt;
    return locale.toString(date, fmt);
}

QPainterPath triangle(qreal x0, qreal x1, qreal cy, qreal h) // points from x0 to x1
{
    QPainterPath t;
    t.moveTo(x0, cy - h / 2);
    t.lineTo(x1, cy);
    t.lineTo(x0, cy + h / 2);
    t.closeSubpath();
    return t;
}
} // namespace

bool NowPlaying::operator==(const NowPlaying &o) const
{
    return available == o.available && playing == o.playing && canNext == o.canNext && canPrevious == o.canPrevious
           && canSeek == o.canSeek && canOpen == o.canOpen && opening == o.opening && player == o.player && title == o.title && artist == o.artist && album == o.album
           && lengthMs == o.lengthMs && positionMs == o.positionMs;
}

CarScreen::CarScreen(QObject *parent) : QObject(parent), m_frame(new QTimer(this))
{
    m_frame->setSingleShot(true);
    m_frame->setInterval(45); // some 20 pictures a second
    connect(m_frame, &QTimer::timeout, this, &CarScreen::changed);
    setDisplay(m_video, QSize(0, 0), QSize());
}

void CarScreen::setDisplay(const QSize &video, const QSize &margin, const QSize &touch)
{
    m_video = video;
    const QSize shown(qMax(1, video.width() - margin.width()), qMax(1, video.height() - margin.height()));
    m_area = QRectF((video.width() - shown.width()) / 2, (video.height() - shown.height()) / 2, shown.width(),
                    shown.height());
    m_touchSize = touch.isEmpty() ? video : touch;
    m_touchMaxX = m_touchMaxY = 0; // detect this car's touch space afresh (see touch())
    // A narrow or square screen must still fit the buttons, which need 5:3.
    m_unit = qMin(m_area.height() / 480, m_area.width() / 800);
    m_pressed = None;
    m_scaledArt = QImage();
    layout();
    emit changed();
}

void CarScreen::setNowPlaying(const NowPlaying &np)
{
    if (np == m_np)
        return;
    m_np = np;
    m_npSince.start();
    layout();
    emit changed();
}

void CarScreen::setArt(const QImage &art)
{
    if (art.isNull() && m_art.isNull())
        return;
    m_art = art;
    m_scaledArt = QImage();
    emit changed();
}

void CarScreen::setNavigator(Navigator *navigator)
{
    m_navigator = navigator;
    connect(navigator, &Navigator::changed, this, [this] {
        if (m_page != Page::Music) {
            layout();
            emit changed();
        }
    });
    const auto relayout = [this](Page page) {
        if (m_page == page) {
            layout();
            emit changed();
        }
    };
    connect(navigator, &Navigator::placesChanged, this, [relayout] { relayout(Page::Places); });
    connect(navigator, &Navigator::planChanged, this, [relayout] { relayout(Page::Plan); });
    connect(navigator, &Navigator::resultsChanged, this, [this, relayout] {
        m_firstResult = 0;
        relayout(Page::Results);
    });
    connect(navigator->map(), &MapView::changed, this, [this] {
        if (showsMap())
            emit changed();
    });
    layout();
}

bool CarScreen::showsMap() const
{
    return m_navigator && ((m_page == Page::Home && dash()) || m_page == Page::Maps || m_page == Page::Plan);
}

QRectF CarScreen::dashSide() const
{
    const QRectF a = pageArea();
    return QRectF(a.right() - u(290), a.top(), u(290), a.height());
}

bool CarScreen::canType() const
{
    return !m_navigator->moving();
}

QRectF CarScreen::menuArea() const
{
    if (m_menuAtBottom)
        return QRectF(m_area.left(), m_area.bottom() - u(72), m_area.width(), u(72));
    return QRectF(m_area.left(), m_area.top(), u(104), m_area.height());
}

QRectF CarScreen::pageArea() const
{
    return m_menuAtBottom ? m_area.adjusted(0, 0, 0, -u(72)) : m_area.adjusted(u(104), 0, 0, 0);
}

void CarScreen::setMenuAtBottom(bool on)
{
    if (on == m_menuAtBottom)
        return;
    m_menuAtBottom = on;
    m_firstResult = 0;
    m_pressed = None;
    layout();
    emit changed();
}

void CarScreen::setClockOnHome(bool on)
{
    if (on == m_clockOnHome)
        return;
    m_clockOnHome = on;
    m_pressed = None;
    layout();
    emit changed();
}

void CarScreen::setAppForMaps(bool on)
{
    if (on == m_appForMaps)
        return;
    m_appForMaps = on;
    m_pressed = None;
    leaveMaps();
    layout();
    emit changed();
}

void CarScreen::leaveMaps()
{
    if (!ownMaps() && m_page != Page::Home && m_page != Page::Music && m_page != Page::Phone && m_page != Page::App)
        setPage(Page::Home);
}

void CarScreen::setMapOnHome(bool on)
{
    if (on == m_mapOnHome)
        return;
    m_mapOnHome = on;
    m_pressed = None;
    layout();
    emit changed();
}

void CarScreen::setAccent(const QColor &c)
{
    const QColor next = c.isValid() ? c : QColor(0xf2, 0xb5, 0x44);
    if (next == m_accent)
        return;
    m_accent = next;
    emit changed();
}

void CarScreen::setCall(Call state, const QString &name, const QString &number, bool muted)
{
    if (state == m_call && name == m_callName && number == m_callNumber && muted == m_callMuted)
        return;
    if (number != m_callNumber || state == Call::None)
        m_callPhoto = QImage(); // a new caller (or none): drop the old photo until the new one arrives
    m_call = state;
    m_callName = name;
    m_callNumber = number;
    m_callMuted = muted;
    m_pressed = None;
    layout(); // the overlay has its own buttons
    emit changed();
}

void CarScreen::setCallPhoto(const QImage &photo)
{
    if (m_callPhoto.cacheKey() == photo.cacheKey())
        return;
    m_callPhoto = photo;
    if (m_call != Call::None)
        emit changed();
}

void CarScreen::setApp(const QString &name)
{
    if (name == m_appName)
        return;
    m_appName = name;
    if (name.isEmpty() && m_page == Page::App)
        setPage(Page::Home);
    leaveMaps();
    layout();
    emit changed();
}

void CarScreen::setAppStatus(const QString &status)
{
    if (status == m_appStatus)
        return;
    m_appStatus = status;
    if (showsApp())
        emit changed();
}

void CarScreen::setAppKeyboard(bool on)
{
    if (on == m_appKeys || (on && !showsApp()))
        return;
    if (on)
        setPage(Page::App);
    m_appKeys = on;
    m_pressed = None;
    layout();
    emit changed();
}

QRectF CarScreen::appKeysRect() const
{
    if (!m_appKeys || !showsApp())
        return QRectF();
    const QRectF a = pageArea();
    const qreal h = 5 * (m_menuAtBottom ? u(43) : u(49)) + u(10);
    return QRectF(a.left(), a.bottom() - h, a.width(), h);
}

void CarScreen::paintAppKeys(QPainter &p)
{
    const QRectF area = appKeysRect();
    if (area.isEmpty())
        return;
    p.fillRect(area, QColor(0x0b, 0x0f, 0x17));
    for (const Hit &h : m_hits) {
        QString label;
        QColor fill = kPanel, ink = kText;
        if (h.button >= Key0 && h.button < Fav0)
            label = kKeys.mid(h.button - Key0, 1).toUpper();
        else if (h.button == HideKeys)
            label = tr("Hide");
        else if (h.button == Space)
            label = tr("space");
        else if (h.button == Erase)
            label = tr("delete");
        else if (h.button == DoSearch) {
            label = tr("Search");
            fill = m_accent;
            ink = kInk;
        } else
            continue;
        box(p, h.rect, pressing(h.button) ? kPressed : fill, u(9));
        paintText(p, h.rect, label, h.button >= Key0 ? 27 : 21, ink, true, Qt::AlignCenter);
    }
}

QRect CarScreen::appRect() const
{
    QRectF a = pageArea();
    if (m_page == Page::Home && dashApp())
        a.setRight(dashSide().left());
    const int x = (int(std::ceil(a.left())) + 1) & ~1, y = (int(std::ceil(a.top())) + 1) & ~1;
    return QRect(x, y, (int(a.right()) - x) & ~1, (int(a.bottom()) - y) & ~1);
}

QImage CarScreen::appOverlay()
{
    QImage image(m_video, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::black);
    QPainter p(&image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    QLinearGradient bg(0, 0, 0, m_video.height());
    bg.setColorAt(0, QColor(0x14, 0x1b, 0x28));
    bg.setColorAt(1, QColor(0x0b, 0x0f, 0x17));
    p.fillRect(image.rect(), bg);
    paintRail(p);
    if (m_page == Page::Home)
        paintHome(p);
    p.setCompositionMode(QPainter::CompositionMode_Clear);
    p.fillRect(appRect(), Qt::transparent);
    p.setCompositionMode(QPainter::CompositionMode_SourceOver);
    paintAppKeys(p);
    return image;
}

void CarScreen::setCallSeconds(int s)
{
    if (s == m_callSeconds)
        return;
    m_callSeconds = s;
    if (m_call == Call::Active)
        emit changed();
}

void CarScreen::setFavorites(const QVector<Contact> &favorites)
{
    m_favorites = favorites;
    m_phoneScroll = 0; // a changed list starts at the top
    if (m_page == Page::Phone) {
        layout();
        emit changed();
    }
}

void CarScreen::setContactMatches(const QVector<Contact> &matches)
{
    m_matches = matches;
    clearPick();       // the list changed; drop any earlier choice
    m_phoneScroll = 0; // a new result set starts at the top
    if (m_page == Page::Phone) {
        layout();
        emit changed();
    }
}

void CarScreen::setPage(Page page)
{
    if (page == m_page)
        return;
    if (m_page == Page::Plan && m_navigator->plan().active && page != m_planFrom) {
        m_navigator->cancelPlan(); // left for something else
        m_navigator->map()->recenter();
    }
    const bool interrupts = m_page == Page::Voice && m_voice != Voice::Idle;
    m_page = page;
    m_appKeys = false;
    m_pressed = None;
    layout();
    emit changed();
    if (interrupts) {
        m_voice = Voice::Idle;
        emit voiceCancel();
    }
}

void CarScreen::speakPressed()
{
    if (!m_navigator)
        return;
    if (m_voice == Voice::Listening) {
        emit voiceFinish();
        return;
    }
    if (m_voice != Voice::Idle)
        return;
    if (m_page != Page::Voice)
        m_voiceFrom = m_page == Page::Plan || m_page == Page::Keyboard ? Page::Places : m_page;
    m_voiceText.clear();
    m_voiceFailed = false;
    m_voiceLevel = 0;
    setPage(Page::Voice);
    emit voiceStart();
}

void CarScreen::setVoice(Voice voice)
{
    if (voice == m_voice || m_page != Page::Voice)
        return;
    m_voice = voice;
    layout();
    emit changed();
}

void CarScreen::setVoiceLevel(double level)
{
    m_voiceLevel += (level - m_voiceLevel) * (level > m_voiceLevel ? 0.6 : 0.2);
    if (m_page == Page::Voice && !m_frame->isActive())
        m_frame->start();
}

void CarScreen::setHeard(const QString &soFar)
{
    if (m_page != Page::Voice || soFar == m_voiceText)
        return;
    m_voiceText = soFar;
    emit changed();
}

void CarScreen::voiceFailed(const QString &message)
{
    if (m_page != Page::Voice)
        return;
    m_voice = Voice::Idle;
    m_voiceFailed = true;
    m_voiceText = message;
    layout();
    emit changed();
}

void CarScreen::voiceDone(const QString &text)
{
    if (m_page != Page::Voice)
        return;
    m_voice = Voice::Idle;
    const QVariantList places = m_navigator->places();
    const VoiceQuery q = VoiceQuery::understand(text, places);
    switch (q.kind) {
    case VoiceQuery::Kind::Nothing:
        voiceFailed(tr("Nothing understood"));
        break;
    case VoiceQuery::Kind::Cancel:
        setPage(m_voiceFrom);
        break;
    case VoiceQuery::Kind::Category:
        activate(Button(Category0 + q.index));
        break;
    case VoiceQuery::Kind::Place:
        setPage(Page::Places); // where Back leads
        openPlan(places.value(q.index).toMap(), false);
        break;
    case VoiceQuery::Kind::Unset:
        voiceFailed(q.text == QLatin1String("home") ? tr("Set home on the phone's Maps page first")
                                                     : tr("Set work on the phone's Maps page first"));
        break;
    case VoiceQuery::Kind::Search:
        m_typed = q.text;
        activate(DoSearch);
        break;
    }
}

void CarScreen::tick()
{
    const int minute = QTime::currentTime().minute();
    if (minute != m_minute || (m_page == Page::Music && m_np.playing && showsProgress())) {
        m_minute = minute;
        emit changed();
    }
}

qint64 CarScreen::positionMs() const
{
    qint64 pos = m_np.positionMs;
    if (m_np.playing && m_npSince.isValid())
        pos += m_npSince.elapsed();
    return qBound<qint64>(0, pos, m_np.lengthMs);
}

bool CarScreen::showsProgress() const
{
    return m_np.lengthMs > 0 && m_np.positionMs >= 0;
}

// ---- layout and input ----

void CarScreen::layout()
{
    m_hits.clear();
    if (m_call != Call::None) { // a call takes over the whole screen
        const QRectF a = pageArea();
        const qreal bw = qMin(u(300), (a.width() - u(60)) / 2), bh = u(96);
        const qreal y = a.bottom() - bh - u(40);
        if (m_call == Call::Incoming) {
            m_hits.append({Reject, QRectF(a.center().x() - bw - u(10), y, bw, bh), true});
            m_hits.append({Answer, QRectF(a.center().x() + u(10), y, bw, bh), true});
        } else { // dialing or active
            m_hits.append({MuteMic, QRectF(a.center().x() - bw - u(10), y, bw, bh), m_call == Call::Active});
            m_hits.append({HangUp, QRectF(a.center().x() + u(10), y, bw, bh), true});
        }
        return;
    }
    const QRectF a = pageArea(), menu = menuArea();
    QVector<Button> nav{NavHome, NavMaps, NavPhone, NavMusic};
    if (!ownMaps())
        nav[1] = NavApp;
    else if (!m_appName.isEmpty())
        nav.append(NavApp);
    const int kNav = nav.size();
    for (int i = 0; i < kNav; ++i)
        m_hits.append({nav[i],
                       m_menuAtBottom ? QRectF(menu.left() + i * menu.width() / kNav, menu.top(), menu.width() / kNav, menu.height())
                                      : QRectF(menu.left(), menu.top() + i * menu.height() / kNav, menu.width(), menu.height() / kNav),
                       true});

    if (m_page == Page::App) { // the rest is the app's, but for the keys
        const QRectF k = appKeysRect().adjusted(u(5), u(5), -u(5), -u(5));
        if (!m_appKeys)
            return;
        const qreal w = k.width() / 10, h = k.height() / 5;
        const auto key = [&](Button b, qreal column, int row, qreal columns) {
            m_hits.append({b, QRectF(k.left() + column * w, k.top() + row * h, columns * w, h).adjusted(u(2.5), u(2.5), -u(2.5), -u(2.5)), true});
        };
        for (int i = 0; i < kKeys.size(); ++i)
            key(Button(Key0 + i), i % 10, i / 10, 1);
        key(HideKeys, 0, 4, 1.6);
        key(Space, 1.6, 4, 4);
        key(Erase, 5.6, 4, 2);
        key(DoSearch, 7.6, 4, 2.4);
        return;
    }

    if (m_page == Page::Phone) { // the Phone page's own list, keyboard and dial pad, not a map page
        m_hits.append({Back, QRectF(a.left() + u(10), a.top() + u(8), u(72), u(64)), true});
        // Two tabs below the field: the letter keyboard (search by name) and the number pad.
        const qreal tabTop = a.top() + u(74), tabH = u(42), tabW = (a.width() - u(32)) / 2;
        m_hits.append({TabKeys, QRectF(a.left() + u(16), tabTop, tabW - u(6), tabH), true});
        m_hits.append({TabPad, QRectF(a.left() + u(22) + tabW, tabTop, tabW - u(6), tabH), true});
        const qreal contentTop = tabTop + tabH + u(10);
        const bool canCall = canDial();

        // A scrollable contact list inside the given viewport: rows follow a finger drag,
        // and up/down arrows page through them when there are more than fit. Fav0+j is the
        // j-th visible slot; m_phoneBase is the contact drawn in it.
        const auto addList = [&](const QRectF &vp) {
            const int n = phoneList().size();
            const qreal rowH = u(76);
            const bool scroll = n * rowH > vp.height() + 0.5;
            const qreal arrowW = scroll ? u(72) : 0;
            const QRectF list(vp.left(), vp.top(), vp.width() - arrowW, vp.height());
            m_phoneListRect = list;
            m_phoneRowH = rowH;
            m_phoneScrollMax = qMax(qreal(0), n * rowH - list.height());
            m_phoneScroll = qBound(qreal(0), m_phoneScroll, m_phoneScrollMax);
            const int first = int(m_phoneScroll / rowH);
            m_phoneBase = first;
            const qreal y0 = list.top() - (m_phoneScroll - first * rowH);
            for (int j = 0; first + j < n && j < 10; ++j) {
                const qreal top = y0 + j * rowH;
                if (top >= list.bottom())
                    break;
                const QRectF vis = QRectF(list.left(), top, list.width(), rowH - u(8)).intersected(list);
                if (vis.height() >= rowH * 0.45) // enough showing to be worth a tap
                    m_hits.append({Button(Fav0 + j), vis, true});
            }
            if (scroll) {
                const qreal ax = list.right() + u(6), aw = arrowW - u(10), ah = (vp.height() - u(8)) / 2;
                m_hits.append({MoreUp, QRectF(ax, vp.top(), aw, ah), m_phoneScroll > 0.5});
                m_hits.append({MoreDown, QRectF(ax, vp.top() + ah + u(8), aw, ah), m_phoneScroll < m_phoneScrollMax - 0.5});
            }
        };

        if (m_phoneKeyboard) { // letters: a narrow contact list on the left, the keyboard on the right
            const qreal listW = qMax(u(248), a.width() * qreal(0.36));
            const qreal kbLeft = a.left() + u(32) + listW, kbW = a.right() - u(10) - kbLeft;
            const qreal kbTop = contentTop, kbH = a.bottom() - u(16) - contentTop, rowH = kbH / 4;
            const qreal w = kbW / 10;
            const qreal rowOff[3] = {0, w / 2, w * 3 / 2}; // centre the 9- and 7-key rows
            const int rowLen[3] = {10, 9, 7};
            int k = 0;
            for (int r = 0; r < 3; ++r)
                for (int cI = 0; cI < rowLen[r]; ++cI, ++k)
                    m_hits.append({Button(Key0 + k),
                                   QRectF(kbLeft + rowOff[r] + cI * w, kbTop + r * rowH, w, rowH).adjusted(u(3), u(3), -u(3), -u(3)), true});
            const qreal by = kbTop + 3 * rowH, eraseW = 2 * w, callW = 3 * w;
            m_hits.append({PadErase, QRectF(kbLeft, by, eraseW, rowH).adjusted(u(3), u(3), -u(3), -u(3)), !m_dial.isEmpty()});
            m_hits.append({Space2, QRectF(kbLeft + eraseW, by, kbW - eraseW - callW, rowH).adjusted(u(3), u(3), -u(3), -u(3)), true});
            m_hits.append({PadCall, QRectF(kbLeft + kbW - callW, by, callW, rowH).adjusted(u(3), u(3), -u(3), -u(3)), canCall});
            addList(QRectF(a.left() + u(16), contentTop, kbLeft - u(16) - (a.left() + u(16)), a.bottom() - u(16) - contentTop));
        } else { // numbers: the pad on the right, the list on the left
            const qreal padW = u(300), padX = a.right() - u(16) - padW;
            const qreal padH = a.bottom() - u(16) - contentTop, kw = padW / 3, kh = padH / 5;
            for (int i = 0; i < kPad.size(); ++i)
                m_hits.append({Button(Pad0 + i),
                               QRectF(padX + (i % 3) * kw, contentTop + (i / 3) * kh, kw, kh).adjusted(u(4), u(4), -u(4), -u(4)), true});
            const qreal by = contentTop + 4 * kh;
            m_hits.append({PadErase, QRectF(padX, by, kw, kh).adjusted(u(4), u(4), -u(4), -u(4)), !m_dial.isEmpty()});
            m_hits.append({PadCall, QRectF(padX + kw, by, 2 * kw, kh).adjusted(u(4), u(4), -u(4), -u(4)), canCall});
            addList(QRectF(a.left() + u(16), contentTop, padX - u(16) - (a.left() + u(16)), a.bottom() - u(16) - contentTop));
        }
        return;
    }

    if (m_navigator && m_page != Page::Music && (m_page != Page::Home || dash() || dashApp())) {
        layoutPages();
        return;
    }
    const bool on = m_np.available;
    const bool play = on || (m_np.canOpen && !m_np.opening);
    if (m_page == Page::Home) {
        const QRectF card(a.left() + u(20), m_clockOnHome || !ownMaps() ? a.bottom() - u(290) : a.center().y() - u(135),
                          a.width() - u(40), u(270));
        // Right of the picture: the title on top, the controls at the bottom.
        const qreal x = card.left() + u(290);
        const qreal gap = (card.right() - u(20) - x) / 3;
        const qreal y = card.bottom() - u(116);
        m_hits.append({Previous, QRectF(x, y, gap, u(100)), on && m_np.canPrevious});
        m_hits.append({PlayPause, QRectF(x + gap, y, gap, u(100)), play});
        m_hits.append({Next, QRectF(x + 2 * gap, y, gap, u(100)), on && m_np.canNext});
        m_hits.append({OpenMusic, card, true}); // last: the controls lie on top of it
        if (!ownMaps()) { // above the music, beside the clock if there is one
            const qreal left = m_clockOnHome ? card.center().x() + u(10) : card.left();
            m_hits.append({OpenApp, QRectF(left, a.top() + u(20), card.right() - left, card.top() - a.top() - u(40)), true});
        }
    } else {
        const qreal x = a.left() + u(326);
        const qreal gap = (a.right() - u(20) - x) / 3;
        const qreal h = m_menuAtBottom ? u(112) : u(130), y = a.bottom() - h - (m_menuAtBottom ? u(6) : u(20));
        m_hits.append({Previous, QRectF(x, y, gap, h), on && m_np.canPrevious});
        m_hits.append({PlayPause, QRectF(x + gap, y, gap, h), play});
        m_hits.append({Next, QRectF(x + 2 * gap, y, gap, h), on && m_np.canNext});
    }
}

void CarScreen::layoutPages()
{
    const QRectF m = pageArea();
    const auto add = [&](int b, const QRectF &r, bool enabled = true) { m_hits.append({Button(b), r, enabled}); };
    const bool driving = navigating() || !m_navigator->destination().isEmpty();
    const auto header = [&] {
        add(Back, QRectF(m.left() + u(10), m.top() + u(8), u(72), u(64)));
        if (m_page != Page::Voice)
            add(Speak, QRectF(m.right() - u(76), m.top() + u(12), u(60), u(60)));
    };

    switch (m_page) {
    case Page::Home: {
        const QRectF side = dashSide();
        const qreal above = m_clockOnHome ? u(112) : u(12);
        const QRectF card(side.left() + u(10), side.top() + above, side.width() - u(22), side.height() - above - u(12));
        const bool on = m_np.available;
        const qreal w = (card.width() - u(16)) / 3, y = card.bottom() - u(98);
        add(Previous, QRectF(card.left() + u(8), y, w, u(90)), on && m_np.canPrevious);
        add(PlayPause, QRectF(card.left() + u(8) + w, y, w, u(90)), on || (m_np.canOpen && !m_np.opening));
        add(Next, QRectF(card.left() + u(8) + 2 * w, y, w, u(90)), on && m_np.canNext);
        add(OpenMusic, card);
        if (dashApp())
            break; // the rest is the app's
        if (!driving) {
            add(WhereTo, QRectF(m.left() + u(16), m.bottom() - u(88), u(230), u(72)));
            add(Speak, QRectF(m.left() + u(256), m.bottom() - u(88), u(72), u(72)));
        }
        add(OpenMap, QRectF(m.left(), m.top(), side.left() - m.left(), m.height()));
        break;
    }
    case Page::Maps: {
        const auto slot = [&](int i) { return QRectF(m.right() - u(84), m.top() + u(16 + (m_menuAtBottom ? 74 : 80) * i), u(68), u(68)); };
        add(ZoomIn, slot(0));
        add(ZoomOut, slot(1));
        if (!m_navigator->map()->following())
            add(Recenter, slot(2));
        else if (navigating())
            add(Overview, slot(2));
        if (navigating())
            add(Mute, slot(3));
        if (driving) {
            add(EndRoute, QRectF(m.left() + u(256), m.bottom() - u(92), u(60), u(76)));
            if (navigating()) {
                add(WhereTo, QRectF(m.left() + u(328), m.bottom() - u(92), u(76), u(76)));
                add(Speak, QRectF(m.left() + u(414), m.bottom() - u(92), u(76), u(76)));
            }
        } else {
            add(WhereTo, QRectF(m.left() + u(16), m.bottom() - u(92), u(250), u(76)));
            add(Speak, QRectF(m.left() + u(276), m.bottom() - u(92), u(76), u(76)));
        }
        break;
    }
    case Page::Places: {
        header();
        add(SearchField, QRectF(m.left() + u(92), m.top() + u(12), m.width() - u(180), u(60)));
        const int n = Navigator::categories().size();
        const qreal w = (m.width() - u(32) - u(8) * (n - 1)) / n;
        for (int i = 0; i < n; ++i)
            add(Category0 + i, QRectF(m.left() + u(16) + i * (w + u(8)), m.top() + u(86), w, u(68)));
        const int count = qMin(rows() - 1, m_navigator->places().size());
        for (int i = 0; i < count; ++i)
            add(Place0 + i, QRectF(m.left() + u(16), m.top() + u(166 + i * 78), m.width() - u(32), u(70)));
        break;
    }
    case Page::Keyboard: {
        header();
        if (!canType())
            break;
        const qreal w = (m.width() - u(20)) / 10, h = (m.height() - u(90)) / 5;
        const qreal top = m.top() + u(84);
        for (int i = 0; i < kKeys.size(); ++i)
            add(Key0 + i, QRectF(m.left() + u(10) + i % 10 * w, top + i / 10 * h, w, h).adjusted(u(3), u(3), -u(3), -u(3)));
        const QRectF last = QRectF(m.left() + u(10), top + 4 * h, m.width() - u(20), h).adjusted(u(3), u(3), -u(3), -u(3));
        add(Erase, QRectF(last.left(), last.top(), u(130), last.height()), !m_typed.isEmpty());
        add(Space, QRectF(last.left() + u(136), last.top(), last.width() - u(316), last.height()));
        add(DoSearch, QRectF(last.right() - u(174), last.top(), u(174), last.height()), m_typed.trimmed().size() > 1);
        break;
    }
    case Page::Results: {
        header();
        const int all = m_navigator->results().size();
        const bool pages = all > rows();
        for (int i = 0; i < shownResults().size(); ++i)
            add(Result0 + i, QRectF(m.left() + u(16), m.top() + u(80 + i * 79), m.width() - u(pages ? 108 : 32), u(71)));
        if (pages) {
            const qreal h = (m.height() - u(100)) / 2;
            add(MoreUp, QRectF(m.right() - u(82), m.top() + u(80), u(68), h), m_firstResult > 0);
            add(MoreDown, QRectF(m.right() - u(82), m.top() + u(88) + h, u(68), h), m_firstResult + rows() < all);
        }
        break;
    }
    case Page::Plan: {
        const PlanState plan = m_navigator->plan();
        add(Back, QRectF(m.left() + u(20), m.top() + u(22), u(56), u(76)));
        for (int i = 0; i < plan.options.size(); ++i)
            add(Option0 + i, QRectF(m.left() + u(16), m.top() + u(116 + i * 84), u(324), u(76)));
        // Above a menu at the bottom there is no room for Start under three routes, but beside them.
        add(StartRoute, m_menuAtBottom ? QRectF(m.right() - u(256), m.bottom() - u(92), u(240), u(72))
                                       : QRectF(m.left() + u(16), m.bottom() - u(88), u(324), u(72)), !plan.options.isEmpty());
        if (plan.canSwitch)
            add(SwitchPlan, QRectF(m.right() - u(256), m.bottom() - u(m_menuAtBottom ? 158 : 80), u(240), u(56)));
        break;
    }
    case Page::Voice:
        header();
        if (m_voice == Voice::Idle || m_voice == Voice::Listening)
            add(Speak, QRectF(m.center().x() - u(75), m.top() + u(96), u(150), u(150)));
        break;
    case Page::Music: break;
    case Page::Phone: break; // handled in layout() before this
    }
}

QVariantList CarScreen::shownResults() const
{
    return m_navigator->results().mid(m_firstResult, rows());
}

void CarScreen::openPlan(const QVariantMap &place, bool asStop)
{
    if (!asStop && !m_navigator->routeChoice()) { // go straight to the fastest route
        m_navigator->go(place);
        setPage(Page::Maps);
        return;
    }
    m_planFrom = m_page;
    m_navigator->planRoute(place, asStop);
    m_navigator->map()->showOverview();
    setPage(Page::Plan);
}

QRectF CarScreen::buttonRect(Button b) const
{
    for (const Hit &h : m_hits)
        if (h.button == b)
            return h.rect;
    return QRectF();
}

CarScreen::Button CarScreen::hit(const QPointF &p) const
{
    for (const Hit &h : m_hits)
        if (h.rect.contains(p))
            return h.enabled ? h.button : None;
    return None;
}

void CarScreen::touch(Touch phase, int x, int y)
{
    // Head units disagree on the touch coordinate space, and the declared touch size does
    // not reveal which they use — both of these declare touch != video:
    //   * a Continental VP2 (video 800x480, touch 1280x704) reports taps in video pixels;
    //   * a Chinese "Linux Sink" (video 1280x720, touch 1280x480, 0x240 margin) reports
    //     them in its 1280x480 visible area.
    // So tell them apart from the taps themselves: a tap beyond the video frame can only be
    // in the (larger) touch space, one beyond the touch frame can only be in video space,
    // and until a tap settles it, a touch frame smaller than the video means the car counts
    // from the visible part. The running max never shrinks, so the choice cannot oscillate,
    // and setDisplay() clears it for each new connection.
    m_touchMaxX = qMax(m_touchMaxX, x);
    m_touchMaxY = qMax(m_touchMaxY, y);
    bool fromVisiblePart;
    if (m_touchSize == m_video)
        fromVisiblePart = false; // same frame: the raw values are already video pixels
    else if (m_touchMaxX > m_video.width() || m_touchMaxY > m_video.height())
        fromVisiblePart = true; // a tap went past the video frame — it must be touch space
    else if (m_touchMaxX > m_touchSize.width() || m_touchMaxY > m_touchSize.height())
        fromVisiblePart = false; // a tap went past the touch frame — it must be video space
    else
        fromVisiblePart = m_touchSize.width() < m_video.width() || m_touchSize.height() < m_video.height();
    QPointF p;
    if (fromVisiblePart) // raw spans the declared touch frame, which fills the visible area
        p = QPointF(m_area.left() + qreal(x) * m_area.width() / m_touchSize.width(),
                    m_area.top() + qreal(y) * m_area.height() / m_touchSize.height());
    else // raw is already in the video's own pixels
        p = QPointF(x, y);
    const Button before = m_pressInside ? m_pressed : None;
    // What begins in the app's page is the app's until the finger is up, wherever it goes.
    if (phase == Touch::Down)
        m_appTouching = showsApp() && QRectF(appRect()).contains(p) && !appKeysRect().contains(p);
    if (m_appTouching) {
        if (phase == Touch::Up || phase == Touch::Cancel)
            m_appTouching = false;
        emit appTouch(phase, p - QPointF(appRect().topLeft()));
        return;
    }
    if (phase == Touch::Down)
        m_panning = m_page == Page::Maps && m_navigator && pageArea().contains(p) && hit(p) == None;
    if (m_panning) {
        // A little play first, so that a tap does not let go of our position.
        if (phase == Touch::Down)
            m_panFrom = p;
        else if (phase == Touch::Move
                 && (!m_navigator->map()->following() || (p - m_panFrom).manhattanLength() > u(14))) {
            m_navigator->map()->pan(p - m_panFrom);
            m_panFrom = p;
            layout();
        }
        if (phase == Touch::Up || phase == Touch::Cancel)
            m_panning = false;
        return;
    }

    // Drag the Phone contact list with a finger (a little play first, so a tap still taps).
    if (phase == Touch::Down)
        m_listMaybe = m_page == Page::Phone && m_phoneScrollMax > 0.5 && m_phoneListRect.contains(p);
    if (m_listMaybe) {
        if (phase == Touch::Down) {
            m_dragFrom = p;
            m_dragStartScroll = m_phoneScroll;
            m_listDragging = false;
            m_pressed = hit(p);
            m_pressInside = m_pressed != None;
            emit changed();
        } else if (phase == Touch::Move) {
            if (!m_listDragging && qAbs(p.y() - m_dragFrom.y()) > u(12)) {
                m_listDragging = true;
                m_pressed = None;
                m_pressInside = false;
            }
            if (m_listDragging) {
                m_phoneScroll = qBound(qreal(0), m_dragStartScroll - (p.y() - m_dragFrom.y()), m_phoneScrollMax);
                layout();
                emit changed();
            }
        } else { // Up or Cancel
            const Button b = (!m_listDragging && phase == Touch::Up && m_pressed != None && hit(p) == m_pressed)
                                 ? m_pressed : None;
            m_pressed = None;
            m_pressInside = false;
            m_listMaybe = false;
            m_listDragging = false;
            if (b != None)
                activate(b);
            else
                emit changed();
        }
        return;
    }

    // Scrub the music progress bar by dragging along it.
    if (phase == Touch::Down)
        m_scrubbing = m_page == Page::Music && !m_seekRect.isEmpty() && m_seekRect.contains(p) && m_np.lengthMs > 0;
    if (m_scrubbing) {
        const qreal frac = qBound(qreal(0), (p.x() - m_seekRect.left()) / m_seekRect.width(), qreal(1));
        m_scrubMs = qint64(frac * m_np.lengthMs);
        if (phase == Touch::Up || phase == Touch::Cancel) {
            m_scrubbing = false;
            if (phase == Touch::Up)
                emit seekRequested(m_scrubMs);
        }
        emit changed();
        return;
    }

    switch (phase) {
    case Touch::Down:
        m_pressed = hit(p);
        m_pressInside = m_pressed != None;
        break;
    case Touch::Move:
        m_pressInside = m_pressed != None && hit(p) == m_pressed;
        break;
    case Touch::Up: {
        const Button b = m_pressed != None && hit(p) == m_pressed ? m_pressed : None;
        m_pressed = None;
        m_pressInside = false;
        if (b != None)
            activate(b);
        break;
    }
    case Touch::Cancel:
        m_pressed = None;
        m_pressInside = false;
        break;
    }
    if ((m_pressInside ? m_pressed : None) != before)
        emit changed();
}

void CarScreen::activate(Button b)
{
    switch (b) {
    case NavHome: setPage(Page::Home); break;
    case NavMaps: setPage(Page::Maps); break;
    case NavPhone:
        m_dial.clear();
        m_matches.clear();
        clearPick();
        m_phoneScroll = 0;
        setPage(Page::Phone);
        emit phoneOpened();
        break;
    case NavApp:
    case OpenApp:
        if (m_page == Page::App)
            setAppKeyboard(!m_appKeys);
        else
            setPage(Page::App);
        break;
    case HideKeys: setAppKeyboard(false); break;
    case OpenMap: setPage(Page::Maps); break;
    case WhereTo: setPage(Page::Places); break;
    case Speak: speakPressed(); break;
    case Back:
        if (m_page == Page::Voice) {
            setPage(m_voiceFrom);
            break;
        }
        if (m_page == Page::Phone) {
            setPage(Page::Home);
            break;
        }
        if (m_page == Page::Plan) {
            m_navigator->cancelPlan();
            m_navigator->map()->recenter();
            setPage(m_planFrom);
        } else {
            setPage(m_page == Page::Places ? Page::Maps : Page::Places);
        }
        break;
    case ZoomIn:
    case ZoomOut:
        m_navigator->map()->zoomBy(b == ZoomIn ? 0.7 : -0.7);
        layout();
        break;
    case Recenter:
    case Overview:
        if (b == Overview)
            m_navigator->map()->showOverview();
        else
            m_navigator->map()->recenter();
        layout();
        break;
    case Mute: // cycle: off -> speak without street names -> speak with them -> off
        if (!m_navigator->voice()) {
            m_navigator->setVoice(true);
            m_navigator->setSayStreets(false);
        } else if (!m_navigator->sayStreets()) {
            m_navigator->setSayStreets(true);
        } else {
            m_navigator->setVoice(false);
        }
        break;
    case EndRoute:
        m_navigator->stop();
        m_navigator->map()->recenter();
        layout();
        break;

    case SearchField:
        m_typed.clear();
        setPage(Page::Keyboard);
        break;
    case Erase:
    case Space:
        if (m_page == Page::App) {
            if (b == Erase)
                emit appErase();
            else
                emit appType(QStringLiteral(" "));
            emit changed();
            break;
        }
        if (b == Erase)
            m_typed.chop(1);
        else if (!m_typed.isEmpty() && !m_typed.endsWith(QLatin1Char(' ')))
            m_typed += QLatin1Char(' ');
        layout();
        emit changed();
        break;
    case DoSearch:
        if (m_page == Page::App) {
            emit appEnter();
            setAppKeyboard(false);
            break;
        }
        m_nearby = false;
        m_navigator->search(m_typed);
        setPage(Page::Results);
        break;
    case MoreUp:
    case MoreDown:
        if (m_page == Page::Phone) { // page the contact list, keeping one row of overlap
            const qreal page = qMax(m_phoneRowH, m_phoneListRect.height() - m_phoneRowH);
            m_phoneScroll = qBound(qreal(0), m_phoneScroll + (b == MoreUp ? -page : page), m_phoneScrollMax);
        } else {
            m_firstResult = qMax(0, m_firstResult + (b == MoreUp ? -rows() : rows()));
        }
        layout();
        emit changed();
        break;
    case StartRoute:
        m_navigator->startPlan();
        setPage(Page::Maps);
        break;
    case SwitchPlan: m_navigator->switchPlan(); break;
    case NavMusic:
    case OpenMusic: setPage(Page::Music); break;
    case Previous: emit previous(); break;
    case PlayPause: emit playPause(); break;
    case Next: emit next(); break;
    case Answer: emit answerCall(); break;
    case Reject: emit rejectCall(); break;
    case HangUp: emit hangUpCall(); break;
    case MuteMic: emit toggleCallMute(); break;
    case TabKeys:
    case TabPad:
        m_phoneKeyboard = b == TabKeys;
        m_phoneScroll = 0;
        clearPick();
        layout();
        emit changed();
        break;
    case Space2:
        clearPick();
        if (!m_dial.endsWith(QLatin1Char(' ')))
            m_dial += QLatin1Char(' ');
        emit dialQueryChanged(m_dial);
        layout();
        emit changed();
        break;
    case PadErase:
        clearPick();
        m_dial.chop(1);
        emit dialQueryChanged(m_dial);
        layout();
        emit changed();
        break;
    case PadCall:
        // Dialling happens only here: the tapped contact if one is picked, else what was
        // typed (exactly, so short codes and USSD stay intact).
        if (canDial())
            emit dialNumber(dialTarget());
        break;
    case None: break;
    default:
        if (b >= Pad0) {
            clearPick();
            m_dial += kPad.mid(b - Pad0, 1);
            emit dialQueryChanged(m_dial);
            layout();
            emit changed();
        } else if (b >= Fav0) {
            const int i = m_phoneBase + (b - Fav0); // the slot's contact, allowing for scroll
            if (i >= 0 && i < phoneList().size()) { // tap only picks it; Call dials it
                m_pickNumber = phoneList()[i].number;
                m_pickName = phoneList()[i].name;
                layout();
                emit changed();
            }
        } else if (b >= Key0 && m_page == Page::App) {
            emit appType(kKeys.mid(b - Key0, 1));
            emit changed();
        } else if (b >= Key0) {
            if (m_page == Page::Phone) { // the Phone search keyboard types into the number/name field
                clearPick();
                m_dial += kAbc.mid(b - Key0, 1);
                emit dialQueryChanged(m_dial);
            } else {
                m_typed += kKeys.mid(b - Key0, 1);
            }
            layout();
            emit changed();
        } else if (b >= Option0) {
            m_navigator->choosePlan(b - Option0);
        } else if (b >= Result0) {
            openPlan(shownResults().value(b - Result0).toMap(), m_nearby);
        } else if (b >= Place0) {
            openPlan(m_navigator->places().value(b - Place0).toMap(), false);
        } else if (b >= Category0) {
            m_nearby = true;
            m_navigator->searchNearby(b - Category0);
            setPage(Page::Results);
        }
        break;
    }
}

bool CarScreen::key(int code, bool down)
{
    Button b = None;
    switch (code) {
    case 3: b = NavHome; break;       // KEYCODE_HOME
    case 4:                           // BACK
        if (showsApp()) {
            if (down)
                emit appBack();
            return true;
        }
        if (hit(buttonRect(Back).center()) == Back)
            b = Back;
        break;
    case 79:                          // HEADSETHOOK
    case 85: b = PlayPause; break;    // MEDIA_PLAY_PAUSE
    case 87: b = Next; break;         // MEDIA_NEXT
    case 88: b = Previous; break;     // MEDIA_PREVIOUS
    case 126:                         // MEDIA_PLAY
        if (!m_np.playing)
            b = PlayPause;
        break;
    case 86:                          // MEDIA_STOP
    case 127:                         // MEDIA_PAUSE
        if (m_np.playing)
            b = PlayPause;
        break;
    case 209: b = NavMusic; break;    // MUSIC
    case 84:                          // SEARCH: the button for speaking, on most steering wheels
    case 219:                         // ASSIST
    case 231:                         // VOICE_ASSIST
        if (!m_navigator)
            return false;
        b = ownMaps() ? Speak : NavApp; // it has a search of its own
        break;
    default: return false;
    }
    if (down && b != None)
        activate(b);
    return true;
}

// ---- drawing ----

void CarScreen::paintCall(QPainter &p)
{
    QLinearGradient bg(0, 0, 0, m_video.height());
    bg.setColorAt(0, QColor(0x12, 0x18, 0x24));
    bg.setColorAt(1, QColor(0x08, 0x0c, 0x14));
    p.fillRect(QRectF(0, 0, m_video.width(), m_video.height()), bg);
    const QRectF a = pageArea();

    const QPointF c(a.center().x(), a.top() + u(104));
    const qreal rad = u(52);
    p.setPen(Qt::NoPen);
    p.setBrush(m_call == Call::Incoming ? kGreen : m_accent);
    p.drawEllipse(c, rad, rad);
    if (!m_callPhoto.isNull()) { // the contact's photo, cropped to the circle
        const QRectF disc(c.x() - rad, c.y() - rad, 2 * rad, 2 * rad);
        p.save();
        QPainterPath clip;
        clip.addEllipse(disc);
        p.setClipPath(clip);
        const QImage scaled = m_callPhoto.scaled(disc.size().toSize(), Qt::KeepAspectRatioByExpanding,
                                                 Qt::SmoothTransformation);
        p.drawImage(disc.center() - QPointF(scaled.width(), scaled.height()) / 2.0, scaled);
        p.restore();
    } else {
        p.setPen(QPen(kInk, u(9), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)); // a handset
        p.setBrush(Qt::NoBrush);
        QPainterPath hs(c + QPointF(-u(15), -u(9)));
        hs.cubicTo(c + QPointF(-u(19), u(1)), c + QPointF(-u(1), u(19)), c + QPointF(u(9), u(15)));
        p.drawPath(hs);
    }

    const QString who = !m_callName.isEmpty() ? m_callName
                        : !m_callNumber.isEmpty() ? m_callNumber : tr("Unknown");
    paintText(p, QRectF(a.left() + u(20), c.y() + u(72), a.width() - u(40), u(46)), who, 34, kText, true, Qt::AlignCenter);
    QString sub;
    if (m_call == Call::Incoming)
        sub = tr("Incoming call");
    else if (m_call == Call::Dialing)
        sub = tr("Calling…");
    else
        sub = QStringLiteral("%1:%2").arg(m_callSeconds / 60, 2, 10, QLatin1Char('0'))
                  .arg(m_callSeconds % 60, 2, 10, QLatin1Char('0'));
    // When we have a name, show the number quietly under it too.
    if (!m_callName.isEmpty() && !m_callNumber.isEmpty() && m_call == Call::Incoming)
        sub = tr("Incoming call") + QStringLiteral("  ·  ") + m_callNumber;
    paintText(p, QRectF(a.left() + u(20), c.y() + u(120), a.width() - u(40), u(34)), sub, 22, kDim, false, Qt::AlignCenter);

    for (const Hit &h : m_hits) {
        const bool pressed = pressing(h.button);
        QColor fill = kCard;
        QString label;
        bool darkText = true;
        switch (h.button) {
        case Answer: fill = kGreen; label = tr("Answer"); break;
        case Reject: fill = kRed; label = tr("Decline"); break;
        case HangUp: fill = kRed; label = tr("Hang up"); break;
        case MuteMic:
            fill = m_callMuted ? m_accent : kCard;
            label = m_callMuted ? tr("Unmute") : tr("Mute");
            darkText = m_callMuted;
            break;
        default: continue;
        }
        box(p, h.rect, pressed ? fill.darker(130) : fill, h.rect.height() / 2);
        paintText(p, h.rect, label, 28, darkText ? kInk : kText, true, Qt::AlignCenter);
    }
}

void CarScreen::paintPhone(QPainter &p)
{
    paintHeader(p, QString());
    const QRectF m = pageArea();

    // The number / name field, right of the Back arrow.
    const qreal fieldLeft = m.left() + u(92);
    const QRectF field(fieldLeft, m.top() + u(12), m.right() - u(16) - fieldLeft, u(56));
    box(p, field, kPanel, field.height() / 2);
    const QRectF fieldText = field.adjusted(u(24), 0, -u(16), 0);
    if (!m_pickNumber.isEmpty()) // a contact was tapped: show who will be called
        paintText(p, fieldText,
                  m_pickName.isEmpty() ? m_pickNumber : m_pickName + QStringLiteral("  ·  ") + m_pickNumber,
                  26, kText, true);
    else if (m_dial.isEmpty())
        paintText(p, fieldText, m_phoneKeyboard ? tr("Search contacts") : tr("Dial a number"), 24, kFaint, true);
    else
        paintText(p, fieldText, m_dial + QLatin1Char('|'), 28, kText, true);

    // The two tabs.
    const auto tab = [&](Button b, const QString &label, bool on) {
        box(p, buttonRect(b), pressing(b) ? kPressed : (on ? m_accent : kPanel), u(12));
        paintText(p, buttonRect(b), label, 22, on ? kInk : kText, true, Qt::AlignCenter);
    };
    tab(TabKeys, tr("Keyboard"), m_phoneKeyboard);
    tab(TabPad, tr("Keypad"), !m_phoneKeyboard);

    // The list (favourites, or the matches while typing), scrolled and clipped to its area.
    const QVector<Contact> &list = phoneList();
    const int n = list.size();
    if (n > 0 && m_phoneRowH > 0) {
        p.save();
        p.setClipRect(m_phoneListRect);
        const qreal y0 = m_phoneListRect.top() - (m_phoneScroll - m_phoneBase * m_phoneRowH);
        for (int j = 0; m_phoneBase + j < n; ++j) {
            const qreal top = y0 + j * m_phoneRowH;
            if (top >= m_phoneListRect.bottom())
                break;
            const Contact &c = list[m_phoneBase + j];
            const bool picked = !m_pickNumber.isEmpty() && c.number == m_pickNumber && c.name == m_pickName;
            const QRectF row(m_phoneListRect.left(), top, m_phoneListRect.width(), m_phoneRowH - u(8));
            paintRow(p, row, pressing(Button(Fav0 + j)) || picked, m_accent, c.name, c.number, QString());
            if (picked) { // ring the chosen contact so it is clearly the one Call will dial
                p.setPen(QPen(m_accent, u(3)));
                p.setBrush(Qt::NoBrush);
                p.drawRoundedRect(row.adjusted(u(1.5), u(1.5), -u(1.5), -u(1.5)), u(16), u(16));
            }
        }
        p.restore();
    } else {
        const QString hint = !m_dial.isEmpty() ? tr("No match — tap Call to dial it")
                                               : tr("No contacts on this phone");
        paintText(p, QRectF(m_phoneListRect.left(), m_phoneListRect.top() + u(14), m_phoneListRect.width(), u(44)), hint,
                  22, kDim, true, Qt::AlignHCenter | Qt::AlignTop);
    }
    // Up/down scroll arrows beside the list (only present when it scrolls).
    const auto arrow = [&](Button b, bool up) {
        const QRectF r = buttonRect(b);
        if (r.isEmpty())
            return;
        const bool on = up ? m_phoneScroll > 0.5 : m_phoneScroll < m_phoneScrollMax - 0.5;
        box(p, r, pressing(b) ? kPressed : kPanel, u(12));
        p.setPen(QPen(on ? kText : kFaint, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const QPointF c = r.center();
        const qreal dy = up ? -u(6) : u(6);
        p.drawLine(c + QPointF(-u(12), dy + (up ? u(9) : -u(9))), c + QPointF(0, dy - (up ? u(9) : -u(9))));
        p.drawLine(c + QPointF(0, dy - (up ? u(9) : -u(9))), c + QPointF(u(12), dy + (up ? u(9) : -u(9))));
    };
    arrow(MoreUp, true);
    arrow(MoreDown, false);

    // Backspace: a left chevron, so it needs no particular font.
    const QRectF erase = buttonRect(PadErase);
    box(p, erase, pressing(PadErase) ? kPressed : kPanel, u(12));
    p.setPen(QPen(m_dial.isEmpty() ? kFaint : kText, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QPointF ec = erase.center();
    p.drawLine(ec + QPointF(u(9), -u(11)), ec + QPointF(-u(9), 0));
    p.drawLine(ec + QPointF(-u(9), 0), ec + QPointF(u(9), u(11)));

    // Call.
    const QRectF call = buttonRect(PadCall);
    const bool canCall = canDial();
    box(p, call, pressing(PadCall) ? kGreen.darker(120) : (canCall ? kGreen : kPanel), u(12));
    paintText(p, call, tr("Call"), 25, canCall ? kInk : kFaint, true, Qt::AlignCenter);

    if (m_phoneKeyboard) { // the letter keyboard
        box(p, buttonRect(Space2), pressing(Space2) ? kPressed : kPanel, u(12));
        paintText(p, buttonRect(Space2), tr("space"), 22, kText, true, Qt::AlignCenter);
        for (int i = 0; i < kAbc.size(); ++i) {
            const Button b = Button(Key0 + i);
            box(p, buttonRect(b), pressing(b) ? kPressed : kPanel, u(10));
            paintText(p, buttonRect(b), kAbc.mid(i, 1).toUpper(), 26, kText, true, Qt::AlignCenter);
        }
    } else { // the dial pad
        for (int i = 0; i < kPad.size(); ++i) {
            const Button b = Button(Pad0 + i);
            box(p, buttonRect(b), pressing(b) ? kPressed : kPanel, u(14));
            paintText(p, buttonRect(b), kPad.mid(i, 1), 34, kText, true, Qt::AlignCenter);
        }
    }
}

void CarScreen::paint(QImage *image)
{
    m_minute = QTime::currentTime().minute();
    if (m_call != Call::None) { // a call takes over the whole screen
        QPainter cp(image);
        cp.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
        paintCall(cp);
        return;
    }
    if (showsMap()) {
        if (m_page == Page::Home)
            paintDash(image);
        else if (m_page == Page::Plan)
            paintPlan(image);
        else
            paintMaps(image);
        if (m_navigator->map()->moving())
            m_frame->start();
    }
    QPainter p(image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    QLinearGradient bg(0, 0, 0, m_video.height());
    bg.setColorAt(0, QColor(0x14, 0x1b, 0x28));
    bg.setColorAt(1, QColor(0x0b, 0x0f, 0x17));
    if (showsMap()) {
        p.fillRect(menuArea(), bg);
        paintRail(p);
        if (m_page == Page::Home) {
            p.fillRect(dashSide(), bg);
            paintHome(p);
        }
        return;
    }
    p.fillRect(image->rect(), bg);
    paintRail(p);
    switch (m_page) {
    case Page::Home:
        paintHome(p);
        if (dashApp())
            paintText(p, appRect(), m_appStatus, 24, kDim, false, Qt::AlignCenter);
        break;
    case Page::Music: paintMusic(p); break;
    case Page::Phone: paintPhone(p); break;
    case Page::App: paintText(p, pageArea(), m_appStatus, 28, kDim, false, Qt::AlignCenter); break;
    default:
        if (!m_navigator)
            paintText(p, pageArea(), tr("No map in this version"), 28, kDim, false, Qt::AlignCenter);
        else if (m_page == Page::Places)
            paintPlaces(p);
        else if (m_page == Page::Keyboard)
            paintKeyboard(p);
        else if (m_page == Page::Voice)
            paintVoice(p);
        else
            paintResults(p);
    }
}

void CarScreen::paintText(QPainter &p, const QRectF &r, const QString &text, qreal size, const QColor &color,
                          bool bold, int align)
{
    QFont f = p.font();
    f.setPixelSize(qMax(1, qRound(u(size))));
    f.setBold(bold);
    p.setFont(f);
    p.setPen(color);
    p.drawText(r, align | Qt::TextSingleLine, QFontMetricsF(f).elidedText(text, Qt::ElideRight, r.width()));
}

void CarScreen::paintRail(QPainter &p)
{
    p.fillRect(menuArea(), QColor(0, 0, 0, 70));
    for (const Hit &h : m_hits) {
        if (h.button != NavHome && h.button != NavMaps && h.button != NavMusic && h.button != NavPhone
            && h.button != NavApp)
            continue;
        const bool current = (h.button == NavHome && m_page == Page::Home)
                             || (h.button == NavMaps && m_page != Page::Home && m_page != Page::Music && m_page != Page::Phone
                                 && m_page != Page::App)
                             || (h.button == NavApp && m_page == Page::App)
                             || (h.button == NavPhone && m_page == Page::Phone)
                             || (h.button == NavMusic && m_page == Page::Music);
        if (m_pressInside && m_pressed == h.button)
            p.fillRect(h.rect, kPressed);
        if (current)
            p.fillRect(m_menuAtBottom ? QRectF(h.rect.left() + u(40), h.rect.top(), h.rect.width() - u(80), u(5))
                                      : QRectF(h.rect.left(), h.rect.top() + u(16), u(5), h.rect.height() - u(32)), m_accent);
        const QColor c = current ? m_accent : kDim;
        // The name is under the picture, or beside it in the lower bar.
        const QPointF o = h.rect.center() - (m_menuAtBottom ? QPointF(u(40), -u(2)) : QPointF(0, u(16)));
        p.setPen(Qt::NoPen);
        p.setBrush(c);
        QPainterPath path;
        if (h.button == NavHome) {
            path.moveTo(o + QPointF(0, -u(24)));
            path.lineTo(o + QPointF(u(27), 0));
            path.lineTo(o + QPointF(u(18), 0));
            path.lineTo(o + QPointF(u(18), u(22)));
            path.lineTo(o + QPointF(u(6), u(22)));
            path.lineTo(o + QPointF(u(6), u(8)));
            path.lineTo(o + QPointF(-u(6), u(8)));
            path.lineTo(o + QPointF(-u(6), u(22)));
            path.lineTo(o + QPointF(-u(18), u(22)));
            path.lineTo(o + QPointF(-u(18), 0));
            path.lineTo(o + QPointF(-u(27), 0));
            path.closeSubpath();
            p.drawPath(path);
        } else if (h.button == NavMaps) {
            path.moveTo(o + QPointF(0, -u(26)));
            path.lineTo(o + QPointF(u(21), u(24)));
            path.lineTo(o + QPointF(0, u(13)));
            path.lineTo(o + QPointF(-u(21), u(24)));
            path.closeSubpath();
            p.drawPath(path);
        } else if (h.button == NavPhone) {
            p.setPen(QPen(c, u(7), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin)); // a handset
            p.setBrush(Qt::NoBrush);
            QPainterPath hs(o + QPointF(-u(16), -u(16)));
            hs.cubicTo(o + QPointF(-u(22), -u(2)), o + QPointF(u(2), u(22)), o + QPointF(u(16), u(16)));
            p.drawPath(hs);
        } else if (h.button == NavApp) { // a road sign
            paintSign(p, o, 1, c);
        } else {
            p.drawEllipse(o + QPointF(-u(12), u(15)), u(9), u(7));
            p.drawEllipse(o + QPointF(u(15), u(10)), u(9), u(7));
            path.moveTo(o + QPointF(-u(7), u(15)));
            path.lineTo(o + QPointF(-u(7), -u(18)));
            path.lineTo(o + QPointF(u(24), -u(24)));
            path.lineTo(o + QPointF(u(24), u(10)));
            path.lineTo(o + QPointF(u(20), u(10)));
            path.lineTo(o + QPointF(u(20), -u(12)));
            path.lineTo(o + QPointF(-u(3), -u(8)));
            path.lineTo(o + QPointF(-u(3), u(15)));
            path.closeSubpath();
            p.drawPath(path);
        }
        paintText(p, m_menuAtBottom ? QRectF(o.x() + u(38), h.rect.top(), u(90), h.rect.height())
                                    : QRectF(h.rect.left(), o.y() + u(28), h.rect.width(), u(28)),
                  h.button == NavHome ? tr("Home") : h.button == NavMaps ? tr("Maps")
                      : h.button == NavPhone ? tr("Phone") : h.button == NavApp ? m_appName : tr("Music"),
                  m_menuAtBottom ? 22 : 19, c, current,
                  m_menuAtBottom ? Qt::AlignLeft | Qt::AlignVCenter : Qt::AlignCenter);
    }
}

// A road sign, for the app's page.
void CarScreen::paintSign(QPainter &p, const QPointF &o, qreal scale, const QColor &color)
{
    p.save();
    p.translate(o);
    p.scale(scale, scale);
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.rotate(45);
    p.drawRoundedRect(QRectF(-u(18), -u(18), u(36), u(36)), u(5), u(5));
    p.rotate(-45);
    p.setPen(QPen(kInk, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    QPainterPath path(QPointF(-u(7), u(10)));
    path.lineTo(-u(7), -u(2));
    path.lineTo(u(8), -u(2));
    path.moveTo(u(2), -u(9));
    path.lineTo(u(9), -u(2));
    path.lineTo(u(2), u(5));
    p.drawPath(path);
    p.restore();
}

QString CarScreen::headline() const
{
    if (m_np.available && !m_np.title.isEmpty())
        return m_np.title;
    return m_np.player.isEmpty() ? tr("No music yet") : m_np.player;
}

QString CarScreen::subline() const
{
    if (m_np.available)
        return m_np.title.isEmpty() ? tr("Choose a song on the phone") : m_np.artist;
    return m_np.opening ? tr("Opening…") : m_np.canOpen ? tr("Press play to open it") : tr("Start it on the phone");
}

void CarScreen::paintHome(QPainter &p)
{
    const QLocale locale = QLocale::system();
    const QDateTime now = QDateTime::currentDateTime();
    const QRectF card = buttonRect(OpenMusic);
    if (dash() || dashApp()) { // the narrow one, beside the map
        const QRectF side = dashSide().adjusted(u(16), 0, -u(16), 0);
        if (m_clockOnHome) {
            paintText(p, QRectF(side.left(), side.top() + u(10), side.width(), u(58)), timeOfDay(now.time()), 48, kText, true);
            paintText(p, QRectF(side.left(), side.top() + u(66), side.width(), u(30)),
                      longDate(locale, now.date()), 20, kDim);
        }
        box(p, card, pressing(OpenMusic) ? kPressed : kPanel, u(18));
        const qreal art = qMin(m_clockOnHome ? u(150) : u(230), card.height() - u(206));
        if (art > u(40))
            paintArt(p, QRectF(card.center().x() - art / 2, card.top() + u(16), art, art));
        const qreal y = card.bottom() - u(174);
        paintText(p, QRectF(card.left() + u(14), y, card.width() - u(28), u(36)), headline(), 23, kText, true, Qt::AlignCenter);
        paintText(p, QRectF(card.left() + u(14), y + u(35), card.width() - u(28), u(30)), subline(), 18, kDim, false, Qt::AlignCenter);
        paintControl(p, Previous);
        paintControl(p, PlayPause);
        paintControl(p, Next);
        return;
    }
    const QRectF top(card.left(), m_area.top(), card.width(), card.top() - m_area.top());
    const QString date = longDate(locale, now.date());
    const QRectF go = buttonRect(OpenApp);
    if (!go.isEmpty()) {
        box(p, go, pressing(OpenApp) ? kPressed : kPanel, u(18));
        const qreal side = u(56), gap = u(18);
        QFont f = p.font();
        f.setPixelSize(qMax(1, qRound(u(34))));
        f.setBold(true);
        const qreal w = qMin(QFontMetricsF(f).width(m_appName) + u(8), go.width() - side - gap - u(24));
        const qreal x = go.center().x() - (side + gap + w) / 2;
        paintSign(p, QPointF(x + side / 2, go.center().y()), 1.2, m_accent);
        paintText(p, QRectF(x + side + gap, go.top(), w, go.height()), m_appName, 34, kText, true);
    }
    if (!m_clockOnHome) {
        // neither
    } else if (!go.isEmpty()) {
        const QRectF half(top.left(), go.top(), go.left() - u(10) - top.left(), go.height());
        const qreal line = half.height() * 0.62;
        paintText(p, QRectF(half.left(), half.top(), half.width(), line), timeOfDay(now.time()), m_menuAtBottom ? 44 : 64, kText, true);
        paintText(p, QRectF(half.left(), half.top() + line, half.width(), half.height() - line), date, 20, kDim);
    } else if (m_menuAtBottom) { // less height, more width: on one line
        paintText(p, top.adjusted(0, u(12), 0, 0), timeOfDay(now.time()), 72, kText, true);
        paintText(p, top.adjusted(0, u(12), 0, 0), date, 26, kDim, false, Qt::AlignRight | Qt::AlignVCenter);
    } else {
        paintText(p, QRectF(top.left(), top.center().y() - u(66), top.width(), u(88)), timeOfDay(now.time()), 80, kText, true);
        paintText(p, QRectF(top.left() + u(3), top.center().y() + u(24), top.width(), u(36)), date, 26, kDim);
    }

    p.setPen(Qt::NoPen);
    p.setBrush(m_pressInside && m_pressed == OpenMusic ? kPressed : kPanel);
    p.drawRoundedRect(card, u(18), u(18));
    paintArt(p, QRectF(card.left() + u(20), card.top() + u(20), u(230), u(230)));
    const QRectF text(card.left() + u(276), card.top() + u(30), card.width() - u(300), u(100));
    paintText(p, QRectF(text.left(), text.top(), text.width(), u(44)), headline(), 32, kText, true);
    paintText(p, QRectF(text.left(), text.top() + u(48), text.width(), u(34)),
              subline(), 24, kDim);
    paintControl(p, Previous);
    paintControl(p, PlayPause);
    paintControl(p, Next);
}

void CarScreen::paintMusic(QPainter &p)
{
    const qreal side = u(290);
    const QRectF a = pageArea();
    const QRectF art(a.left() + u(20), a.center().y() - side / 2, side, side);
    paintArt(p, art);

    const qreal x = a.left() + u(336);
    const qreal w = a.right() - u(24) - x;
    qreal y = a.center().y() - u(m_menuAtBottom ? 192 : 180);
    const bool on = m_np.available;
    if (on && !m_np.title.isEmpty())
        paintText(p, QRectF(x, y, w, u(28)), m_np.player, 20, m_accent);
    QString title = headline();
    QFont f = p.font();
    f.setPixelSize(qMax(1, qRound(u(34))));
    f.setBold(true);
    const QFontMetricsF metrics(f);
    if (metrics.width(title) > w) { // two lines, broken at the last space that fits
        int cut = title.size();
        while (cut > 0 && metrics.width(title.left(cut)) > w)
            cut = title.left(cut).lastIndexOf(QLatin1Char(' '));
        if (cut > 0) {
            paintText(p, QRectF(x, y + u(36), w, u(48)), title.left(cut), 34, kText, true);
            title = title.mid(cut + 1);
            y += u(42);
        }
    }
    paintText(p, QRectF(x, y + u(36), w, u(48)), title, 34, kText, true);
    paintText(p, QRectF(x, y + u(88), w, u(36)), subline(), 25, kDim);
    paintText(p, QRectF(x, y + u(124), w, u(30)), m_np.album, 21, kFaint);

    m_seekRect = QRectF();
    if (showsProgress()) {
        const qint64 pos = m_scrubbing ? m_scrubMs : positionMs();
        const QRectF bar(x, y + u(176), w, u(8));
        // A finger-sized touch band around the thin bar, remembered for touch() to scrub.
        if (m_np.canSeek)
            m_seekRect = bar.adjusted(0, -u(22), 0, u(22));
        const qreal fill = qBound(qreal(0), bar.width() * pos / qMax<qint64>(1, m_np.lengthMs), bar.width());
        p.setPen(Qt::NoPen);
        p.setBrush(kPressed);
        p.drawRoundedRect(bar, u(4), u(4));
        p.setBrush(m_accent);
        p.drawRoundedRect(QRectF(bar.left(), bar.top(), qMax(bar.height(), fill), bar.height()), u(4), u(4));
        if (m_np.canSeek) { // a grab knob at the play head, larger while dragging
            p.setBrush(m_scrubbing ? kText : m_accent);
            p.drawEllipse(QPointF(bar.left() + fill, bar.center().y()), m_scrubbing ? u(11) : u(8), m_scrubbing ? u(11) : u(8));
        }
        const QRectF times(x, bar.bottom() + u(10), w, u(26));
        paintText(p, times, clockText(pos), 19, m_scrubbing ? kText : kDim, m_scrubbing);
        paintText(p, times, clockText(m_np.lengthMs), 19, kDim, false, Qt::AlignRight | Qt::AlignVCenter);
    }
    paintControl(p, Previous);
    paintControl(p, PlayPause);
    paintControl(p, Next);
}

// Up to so many lines; returns how many it took.
int CarScreen::paintWrapped(QPainter &p, const QRectF &r, const QString &text, qreal size, const QColor &color, int lines)
{
    QFont f = p.font();
    f.setPixelSize(qMax(1, qRound(u(size))));
    f.setBold(true);
    const QFontMetricsF metrics(f);
    QString rest = text;
    int line = 0;
    for (; line < lines && !rest.isEmpty(); ++line) {
        int cut = rest.size();
        if (line + 1 < lines)
            while (cut > 0 && metrics.width(rest.left(cut)) > r.width())
                cut = rest.left(cut).lastIndexOf(QLatin1Char(' '));
        if (cut <= 0)
            cut = rest.size();
        paintText(p, QRectF(r.left(), r.top() + line * u(size * 1.25), r.width(), u(size * 1.25)), rest.left(cut), size,
                  color, true);
        rest = rest.mid(cut + 1);
    }
    return line;
}

void CarScreen::box(QPainter &p, const QRectF &r, const QColor &c, qreal radius)
{
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawRoundedRect(r, radius, radius);
}

void CarScreen::paintLoupe(QPainter &p, const QPointF &c, const QColor &color)
{
    p.setPen(QPen(color, u(4), Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    const QPointF o = c - QPointF(u(3), u(3));
    p.drawEllipse(o, u(11), u(11));
    p.drawLine(o + QPointF(u(8), u(8)), o + QPointF(u(17), u(17)));
}

void CarScreen::paintLanes(QPainter &p, const QRectF &r, const QVector<RouteStep::Lane> &lanes)
{
    using Turn = RouteStep::Turn;
    const qreal step = qMin(u(44), r.width() / qMax(1, lanes.size()));
    qreal x = r.center().x() - step * lanes.size() / 2;
    for (const RouteStep::Lane &lane : lanes) {
        const QRectF spot(x + step / 2 - u(17), r.center().y() - u(17), u(34), u(34));
        const QColor c = lane.good ? kText : QColor(255, 255, 255, 80);
        // Straight on first, and the other arrows over it.
        for (Turn t : {Turn::Straight, Turn::SlightLeft, Turn::SlightRight, Turn::Left, Turn::Right, Turn::SharpLeft,
                       Turn::SharpRight, Turn::UTurn})
            if (lane.arrows & (1 << int(t)))
                paintTurn(p, spot, t, c);
        x += step;
        if (&lane != &lanes.last())
            p.fillRect(QRectF(x - u(0.75), r.top() + u(8), u(1.5), r.height() - u(16)), QColor(255, 255, 255, 60));
    }
}

void CarScreen::paintSpeed(QPainter &p, const QPointF &corner, const NavState &nav)
{
    if (nav.speed.isEmpty())
        return;
    const QRectF pill(corner.x() - u(84), corner.y() - u(72), u(84), u(72));
    box(p, pill, kCard, u(16));
    paintText(p, QRectF(pill.left(), pill.top() + u(6), pill.width(), u(38)), nav.speed, 32, nav.speeding ? kRed : kText, true,
              Qt::AlignCenter);
    paintText(p, QRectF(pill.left(), pill.top() + u(42), pill.width(), u(22)), nav.speedUnit, 16, kDim, false, Qt::AlignCenter);
    if (nav.cameraType > 0) { // discreet speed-camera badge above the speed pill
        const double bw = u(156);
        const QRectF cam(corner.x() - bw, pill.top() - u(54), bw, u(44));
        box(p, cam, kCard, u(14));
        const QColor accent = nav.cameraType == 2 ? kRed : m_accent; // red-light in red
        const QRectF body(cam.left() + u(16), cam.center().y() - u(11), u(30), u(22));
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRoundedRect(body, u(4), u(4));
        p.setBrush(kInk);
        p.drawEllipse(body.center(), u(6), u(6)); // lens
        p.setBrush(accent);
        p.drawEllipse(QPointF(body.right() + u(4), body.top() + u(2)), u(2.5), u(2.5)); // flash
        QString txt = QString::number(nav.cameraDistance) + QStringLiteral(" m");
        if (nav.cameraLimit > 0)
            txt += QStringLiteral("  ") + QString::number(nav.cameraLimit);
        paintText(p, QRectF(body.right() + u(14), cam.top(), cam.right() - body.right() - u(20), cam.height()),
                  txt, 22, kText, true, Qt::AlignLeft | Qt::AlignVCenter);
    }
    if (!nav.limit)
        return;
    const bool american = nav.speedUnit == tr("mph");
    const QRectF sign(pill.left() - u(american ? 70 : 78), corner.y() - u(american ? 76 : 72), u(american ? 62 : 70), u(american ? 76 : 70));
    const QString limit = QString::number(nav.limit);
    if (american) {
        box(p, sign, Qt::white, u(8));
        p.setPen(QPen(Qt::black, u(2)));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(sign.adjusted(u(3), u(3), -u(3), -u(3)), u(5), u(5));
        paintText(p, QRectF(sign.left(), sign.top() + u(6), sign.width(), u(15)), QStringLiteral("SPEED"), 12, Qt::black, true, Qt::AlignCenter);
        paintText(p, QRectF(sign.left(), sign.top() + u(19), sign.width(), u(15)), QStringLiteral("LIMIT"), 12, Qt::black, true, Qt::AlignCenter);
        paintText(p, QRectF(sign.left(), sign.top() + u(33), sign.width(), u(38)), limit, 33, Qt::black, true, Qt::AlignCenter);
    } else {
        p.setPen(QPen(QColor(0xd4, 0x1f, 0x26), u(8)));
        p.setBrush(Qt::white);
        p.drawEllipse(sign.adjusted(u(4), u(4), -u(4), -u(4)));
        paintText(p, sign, limit, limit.size() > 2 ? 24 : 29, Qt::black, true, Qt::AlignCenter);
    }
}

// The home screen's map, with the next turn on it.
void CarScreen::paintDash(QImage *image)
{
    MapView *map = m_navigator->map();
    const NavState nav = m_navigator->state();
    const QRectF area = buttonRect(OpenMap);
    map->paint(image, area, area.adjusted(u(10), u(nav.active ? 110 : 10), -u(10), -u(24)), m_unit);
    QPainter p(image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    if (nav.active) {
        const QRectF top(area.left() + u(12), area.top() + u(12), area.width() - u(24), u(92));
        box(p, top, kBanner, u(18));
        paintTurn(p, QRectF(top.left() + u(14), top.top() + u(16), u(60), u(60)), nav.turn, kText);
        paintText(p, QRectF(top.left() + u(88), top.top() + u(6), top.width() - u(100), u(44)), nav.distance, 34, kText, true);
        paintText(p, QRectF(top.left() + u(88), top.top() + u(49), top.width() - u(100), u(34)), nav.text, 21, QColor(0xd6, 0xe8, 0xf7), true);
        const QRectF trip(area.left() + u(12), area.bottom() - u(64), u(230), u(52));
        box(p, trip, kCard, u(26));
        paintText(p, QRectF(trip.left() + u(20), trip.top(), u(100), trip.height()), nav.minutes, 24, kGreen, true);
        paintText(p, QRectF(trip.left() + u(124), trip.top(), u(98), trip.height()), nav.arrival, 21, kText);
    } else if (!nav.message.isEmpty()) {
        const QRectF top(area.left() + u(12), area.top() + u(12), area.width() - u(24), u(56));
        box(p, top, kCard, u(18));
        paintText(p, top.adjusted(u(18), 0, -u(12), 0), nav.message, 23, kText, true);
    }
    paintCredit(p, area);
    const QRectF where = buttonRect(WhereTo);
    if (!where.isEmpty()) {
        box(p, where, pressing(WhereTo) ? kPressed : kCard, where.height() / 2);
        paintLoupe(p, QPointF(where.left() + u(38), where.center().y()), m_accent);
        paintText(p, where.adjusted(u(68), 0, -u(12), 0), tr("Where to?"), 26, kText, true);
        paintSpeak(p, kCard);
    }
}

void CarScreen::paintMaps(QImage *image)
{
    MapView *map = m_navigator->map();
    const NavState nav = m_navigator->state();
    const QRectF area = pageArea();
    const bool panel = nav.active || !nav.message.isEmpty();
    map->paint(image, area, area.adjusted(panel ? u(326) : u(16), u(10), -u(panel && !map->overview() ? 24 : 96), -u(24)), m_unit);

    QPainter p(image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    const qreal left = area.left() + u(16);

    if (nav.active) {
        const qreal lanes = nav.lanes.isEmpty() ? 0 : u(52), then = nav.then.isEmpty() ? 0 : u(50);
        const QRectF top(left, area.top() + u(16), u(300), u(172) + lanes + then);
        box(p, top, kCard, u(18));
        QPainterPath shape;
        shape.setFillRule(Qt::WindingFill);
        const QRectF blue(top.left(), top.top(), top.width(), u(172));
        shape.addRoundedRect(blue, u(18), u(18));
        if (lanes + then > 0)
            shape.addRect(blue.adjusted(0, u(40), 0, 0));
        p.setPen(Qt::NoPen);
        p.setBrush(kBanner);
        p.drawPath(shape);
        paintTurn(p, QRectF(blue.left() + u(18), blue.top() + u(14), u(72), u(72)), nav.turn, kText);
        paintText(p, QRectF(blue.left() + u(106), blue.top() + u(14), blue.width() - u(118), u(72)), nav.distance, 46, kText, true);
        paintWrapped(p, blue.adjusted(u(20), u(96), -u(14), 0), nav.text, 26, QColor(0xd6, 0xe8, 0xf7), 2);
        if (lanes > 0)
            paintLanes(p, QRectF(blue.left() + u(10), blue.bottom(), blue.width() - u(20), lanes), nav.lanes);
        if (then > 0)
            paintText(p, QRectF(blue.left() + u(20), blue.bottom() + lanes, blue.width() - u(32), then),
                      tr("Then: %1").arg(nav.then.left(1).toLower() + nav.then.mid(1)), 21, kDim);

        const QRectF trip(left, area.bottom() - u(92), u(300), u(76));
        box(p, trip, kCard, u(18));
        paintText(p, QRectF(trip.left() + u(18), trip.top(), u(104), trip.height()), nav.minutes, 29, kGreen, true);
        paintText(p, QRectF(trip.left() + u(126), trip.top() + u(8), u(114), u(32)), nav.arrival, 23, kText, true);
        paintText(p, QRectF(trip.left() + u(126), trip.top() + u(38), u(114), u(30)), nav.left, 21, kDim);
    } else if (!nav.message.isEmpty()) {
        const QRectF top(left, area.top() + u(16), u(300), u(92));
        box(p, top, kCard, u(18));
        paintWrapped(p, top.adjusted(u(20), u(14), -u(14), 0), nav.message, 25, kText, 2);
        if (!m_navigator->destination().isEmpty()) {
            box(p, QRectF(left, area.bottom() - u(92), u(300), u(76)), kCard, u(18));
            paintText(p, QRectF(left + u(18), area.bottom() - u(92), u(216), u(76)), m_navigator->destination(), 24, kText, true);
        }
    } else if (!m_navigator->hasFix()) {
        const QRectF top(left, area.top() + u(16), u(230), u(56));
        box(p, top, kCard, u(28));
        paintText(p, top, tr("Waiting for GPS"), 23, kDim, false, Qt::AlignCenter);
    }
    paintSpeed(p, QPointF(area.right() - u(16), area.bottom() - u(22)), nav);

    for (const Hit &h : m_hits) {
        const bool pressed = pressing(h.button);
        const QPointF c = h.rect.center();
        const QPen pen(kText, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        switch (h.button) {
        case ZoomIn:
        case ZoomOut:
        case Recenter:
        case Overview:
        case Mute:
            box(p, h.rect, pressed ? kPressed : kCard, h.rect.width() / 2);
            p.setPen(pen);
            p.setBrush(Qt::NoBrush);
            if (h.button == ZoomIn || h.button == ZoomOut)
                p.drawLine(c - QPointF(u(13), 0), c + QPointF(u(13), 0));
            if (h.button == ZoomIn)
                p.drawLine(c - QPointF(0, u(13)), c + QPointF(0, u(13)));
            if (h.button == Recenter) {
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x7f, 0xb4, 0xff));
                QPainterPath arrow;
                arrow.moveTo(c + QPointF(0, -u(18)));
                arrow.lineTo(c + QPointF(u(14), u(15)));
                arrow.lineTo(c + QPointF(0, u(8)));
                arrow.lineTo(c + QPointF(-u(14), u(15)));
                arrow.closeSubpath();
                p.drawPath(arrow);
            }
            if (h.button == Overview) { // a road between two places
                p.setPen(QPen(kText, u(4), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                QPainterPath road(c + QPointF(-u(13), u(9)));
                road.cubicTo(c + QPointF(-u(13), -u(10)), c + QPointF(u(13), u(10)), c + QPointF(u(13), -u(9)));
                p.drawPath(road);
                p.setPen(Qt::NoPen);
                p.setBrush(kText);
                p.drawEllipse(c + QPointF(-u(13), u(14)), u(6), u(6));
                p.setBrush(kRed);
                p.drawEllipse(c + QPointF(u(13), -u(14)), u(6), u(6));
            }
            if (h.button == Mute) { // a loudspeaker
                p.setPen(Qt::NoPen);
                p.setBrush(kText);
                QPainterPath horn;
                horn.moveTo(c + QPointF(-u(19), -u(6)));
                horn.lineTo(c + QPointF(-u(11), -u(6)));
                horn.lineTo(c + QPointF(-u(1), -u(15)));
                horn.lineTo(c + QPointF(-u(1), u(15)));
                horn.lineTo(c + QPointF(-u(11), u(6)));
                horn.lineTo(c + QPointF(-u(19), u(6)));
                horn.closeSubpath();
                p.drawPath(horn);
                // Three states: off (red X), speak without street names (one wave),
                // speak with street names (two waves).
                const bool speaks = m_navigator->voice();
                p.setPen(QPen(speaks ? kText : kRed, u(3.5), Qt::SolidLine, Qt::RoundCap));
                p.setBrush(Qt::NoBrush);
                if (speaks) {
                    p.drawArc(QRectF(c.x() - u(6), c.y() - u(8), u(16), u(16)), -50 * 16, 100 * 16);
                    if (m_navigator->sayStreets()) // the farther wave means the names are spoken too
                        p.drawArc(QRectF(c.x() - u(12), c.y() - u(15), u(30), u(30)), -50 * 16, 100 * 16);
                } else {
                    p.drawLine(c + QPointF(u(6), -u(7)), c + QPointF(u(20), u(7)));
                    p.drawLine(c + QPointF(u(20), -u(7)), c + QPointF(u(6), u(7)));
                }
            }
            break;
        case WhereTo:
            box(p, h.rect, pressed ? kPressed : kCard, qMin(h.rect.width(), h.rect.height()) / 2);
            if (h.rect.width() < u(100)) {
                paintLoupe(p, c, m_accent);
                break;
            }
            paintLoupe(p, QPointF(h.rect.left() + u(43), c.y()), m_accent);
            paintText(p, h.rect.adjusted(u(72), 0, -u(16), 0), tr("Where to?"), 28, kText, true);
            break;
        case Speak: paintSpeak(p, kCard); break;
        case EndRoute:
            if (pressed)
                box(p, h.rect, kPressed, u(18));
            p.setPen(QPen(kRed, u(5), Qt::SolidLine, Qt::RoundCap));
            p.drawLine(c - QPointF(u(11), u(11)), c + QPointF(u(11), u(11)));
            p.drawLine(c - QPointF(u(11), -u(11)), c + QPointF(u(11), -u(11)));
            break;
        default: break;
        }
    }
    paintCredit(p, area);
}

// The map's makers ask for this.
void CarScreen::paintCredit(QPainter &p, const QRectF &area)
{
    const QRectF pill(area.right() - u(222), area.bottom() - u(18), u(222), u(18));
    p.fillRect(pill, QColor(0x16, 0x1b, 0x24, 150));
    paintText(p, pill.adjusted(0, 0, -u(6), 0), QStringLiteral("© OpenStreetMap, OpenMapTiles"), 12, QColor(0xe3, 0xe8, 0xf0),
              false, Qt::AlignRight | Qt::AlignVCenter);
}

// The routes to choose from.
void CarScreen::paintPlan(QImage *image)
{
    MapView *map = m_navigator->map();
    const PlanState plan = m_navigator->plan();
    const QRectF area = pageArea();
    map->paint(image, area, area.adjusted(u(352), u(16), -u(16), -u((plan.canSwitch ? 66 : 0) + (m_menuAtBottom ? 100 : 24))), m_unit);

    QPainter p(image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    paintCredit(p, area);
    const QRectF head(area.left() + u(16), area.top() + u(16), u(324), u(92));
    box(p, head, kCard, u(18));
    const QRectF back = buttonRect(Back);
    if (pressing(Back))
        box(p, back, kPressed, u(16));
    const QPointF c = back.center();
    p.setPen(QPen(kText, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawLine(c + QPointF(u(7), -u(14)), c + QPointF(-u(7), 0));
    p.drawLine(c + QPointF(-u(7), 0), c + QPointF(u(7), u(14)));
    const QRectF text(back.right() + u(6), head.top() + u(8), head.right() - back.right() - u(18), u(40));
    paintText(p, plan.detail.isEmpty() ? text.adjusted(0, u(18), 0, u(18)) : text, plan.place, 26, kText, true);
    paintText(p, text.translated(0, u(38)), plan.detail, 19, kDim);

    if (!plan.message.isEmpty()) {
        const QRectF r(head.left(), area.top() + u(116), head.width(), u(84));
        box(p, r, kCard, u(18));
        paintWrapped(p, r.adjusted(u(18), u(10), -u(14), 0), plan.message, 24, kDim, 2);
    }
    for (int i = 0; i < plan.options.size(); ++i) {
        const PlanState::Option &o = plan.options[i];
        const QRectF r = buttonRect(Button(Option0 + i));
        const bool chosen = i == plan.chosen;
        box(p, r, pressing(Button(Option0 + i)) ? kPressed : kCard, u(16));
        if (chosen && plan.options.size() > 1) {
            p.setPen(QPen(QColor(0x4d, 0x92, 0xff), u(3)));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(r.adjusted(u(1.5), u(1.5), -u(1.5), -u(1.5)), u(15), u(15));
        }
        paintText(p, QRectF(r.left() + u(18), r.top() + u(6), u(190), u(38)), o.minutes, 28, chosen ? kGreen : kText, true);
        paintText(p, QRectF(r.right() - u(130), r.top() + u(6), u(114), u(38)), o.distance, 22, kText, false,
                  Qt::AlignRight | Qt::AlignVCenter);
        const double delayW = o.delay.isEmpty() ? 0 : u(132);
        paintText(p, QRectF(r.left() + u(18), r.top() + u(42), r.width() - u(34) - delayW, u(28)),
                  o.via.isEmpty() ? QString() : tr("via %1").arg(o.via), 18, kDim);
        if (!o.delay.isEmpty()) { // how much current traffic adds, in red with a little jam glyph
            const QColor jam(0xe0, 0x3b, 0x2f);
            const QRectF dz(r.right() - u(18) - delayW, r.top() + u(42), delayW, u(28));
            const QRectF icon(dz.left(), dz.center().y() - u(8), u(16), u(16));
            p.setPen(Qt::NoPen);
            p.setBrush(jam);
            for (int b = 0; b < 3; ++b) // three stacked bars, like a queue of cars
                p.drawRoundedRect(QRectF(icon.left(), icon.top() + b * u(6), u(16), u(3)), u(1.5), u(1.5));
            paintText(p, QRectF(dz.left() + u(24), dz.top(), dz.width() - u(24), dz.height()),
                      o.delay, 20, jam, true, Qt::AlignLeft | Qt::AlignVCenter);
        }
    }
    const bool ready = !plan.options.isEmpty();
    const QRectF start = buttonRect(StartRoute);
    box(p, start, !ready ? kCard : pressing(StartRoute) ? m_accent.darker(130) : m_accent, start.height() / 2);
    paintText(p, start, plan.asStop ? tr("Add stop") : tr("Start"), 30, ready ? kInk : kFaint, true, Qt::AlignCenter);
    const QRectF other = buttonRect(SwitchPlan);
    if (!other.isEmpty()) {
        box(p, other, pressing(SwitchPlan) ? kPressed : kCard, other.height() / 2);
        paintText(p, other, plan.asStop ? tr("Go here instead") : tr("Add as a stop"), 23, kText, true, Qt::AlignCenter);
    }
    if (!plan.trafficStatus.isEmpty()) { // small toast over the map while we ask Google
        const QRectF pill(area.right() - u(292), area.top() + u(28), u(276), u(40));
        box(p, pill, kCard, pill.height() / 2);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xe8, 0x82, 0x0c)); // amber dot: working
        p.drawEllipse(QPointF(pill.left() + u(24), pill.center().y()), u(7), u(7));
        paintText(p, QRectF(pill.left() + u(42), pill.top(), pill.width() - u(52), pill.height()),
                  plan.trafficStatus, 19, kText, false, Qt::AlignLeft | Qt::AlignVCenter);
    }
}

void CarScreen::paintHeader(QPainter &p, const QString &title)
{
    const QRectF back = buttonRect(Back);
    const QPointF c = back.center();
    if (pressing(Back))
        box(p, back, kPressed, u(16));
    p.setPen(QPen(kText, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawLine(c + QPointF(u(7), -u(14)), c + QPointF(-u(7), 0));
    p.drawLine(c + QPointF(-u(7), 0), c + QPointF(u(7), u(14)));
    paintText(p, QRectF(back.right() + u(8), back.top(), pageArea().right() - back.right() - u(96), back.height()), title, 32, kText, true);
}

void CarScreen::paintRow(QPainter &p, const QRectF &r, bool pressed, const QColor &dot, const QString &name,
                         const QString &detail, const QString &right)
{
    box(p, r, pressed ? kPressed : kPanel, u(16));
    p.setBrush(dot);
    p.drawEllipse(QPointF(r.left() + u(34), r.center().y()), u(9), u(9));
    const QRectF text = r.adjusted(u(66), u(6), -u(right.isEmpty() ? 16 : 120), -u(6));
    paintText(p, detail.isEmpty() ? text : QRectF(text.left(), text.top(), text.width(), u(32)), name, 25, kText, true);
    paintText(p, QRectF(text.left(), text.top() + u(31), text.width(), u(27)), detail, 19, kDim);
    paintText(p, QRectF(r.right() - u(116), r.top(), u(100), r.height()), right, 21, m_accent, true, Qt::AlignRight | Qt::AlignVCenter);
}

void CarScreen::paintPlaces(QPainter &p)
{
    const QRectF m = pageArea();
    paintHeader(p, QString());
    const QRectF field = buttonRect(SearchField);
    box(p, field, pressing(SearchField) ? kPressed : kPanel, field.height() / 2);
    paintLoupe(p, QPointF(field.left() + u(36), field.center().y()), m_accent);
    paintText(p, field.adjusted(u(66), 0, -u(16), 0), navigating() ? tr("Search for a stop") : tr("Where to?"), 25, kDim, true);
    paintSpeak(p, kPanel);

    for (int i = 0; i < Navigator::categories().size(); ++i) {
        const Button b = Button(Category0 + i);
        box(p, buttonRect(b), pressing(b) ? kPressed : QColor(0x2a, 0x37, 0x4c), u(18));
        paintText(p, buttonRect(b), tr(Navigator::categories()[i].label), 21, kText, true, Qt::AlignCenter);
    }

    const QVariantList places = m_navigator->places();
    if (places.isEmpty())
        paintText(p, m.adjusted(0, u(160), 0, 0), tr("Places you go to appear here"), 24, kDim, false, Qt::AlignCenter);
    for (int i = 0; i < qMin(rows() - 1, places.size()); ++i) {
        const QVariantMap place = places[i].toMap();
        const QString kind = place.value(QStringLiteral("kind")).toString();
        const QString name = place.value(QStringLiteral("name")).toString();
        const bool named = kind == QLatin1String("home") || kind == QLatin1String("work");
        paintRow(p, buttonRect(Button(Place0 + i)), pressing(Button(Place0 + i)), named ? m_accent : kFaint,
                 !named ? name : kind == QLatin1String("home") ? tr("Home") : tr("Work"),
                 named ? name : place.value(QStringLiteral("detail")).toString(), QString());
    }
}

void CarScreen::paintKeyboard(QPainter &p)
{
    const QRectF m = pageArea();
    paintHeader(p, QString());
    const QRectF field(m.left() + u(92), m.top() + u(12), m.width() - u(180), u(60));
    box(p, field, kPanel, field.height() / 2);
    paintSpeak(p, kPanel);
    if (m_typed.isEmpty())
        paintText(p, field.adjusted(u(26), 0, -u(16), 0), tr("Place or address"), 25, kFaint, true);
    else
        paintText(p, field.adjusted(u(26), 0, -u(16), 0), m_typed + QLatin1Char('|'), 27, kText, true);
    if (!canType()) {
        paintText(p, m.adjusted(0, 0, 0, -u(40)), tr("The keyboard waits until the car stands still"), 25, kText, true, Qt::AlignCenter);
        paintText(p, m.adjusted(0, u(40), 0, 0), tr("Tap the microphone and say it instead"), 22, kDim, false, Qt::AlignCenter);
        return;
    }
    for (const Hit &h : m_hits) {
        QString label;
        QColor fill = kPanel, ink = h.enabled ? kText : kFaint;
        if (h.button >= Key0)
            label = kKeys.mid(h.button - Key0, 1).toUpper();
        else if (h.button == Space)
            label = tr("space");
        else if (h.button == Erase)
            label = tr("delete");
        else if (h.button == DoSearch) {
            label = tr("Search");
            if (h.enabled) {
                fill = m_accent;
                ink = kInk;
            }
        } else
            continue;
        box(p, h.rect, pressing(h.button) ? kPressed : fill, u(10));
        paintText(p, h.rect, label, h.button >= Key0 ? 28 : 23, ink, true, Qt::AlignCenter);
    }
}

void CarScreen::paintMicrophone(QPainter &p, const QPointF &c, qreal size, const QColor &color)
{
    p.save();
    p.translate(c);
    p.scale(size / 40, size / 40); // drawn 40 high
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawRoundedRect(QRectF(-6.5, -20, 13, 25), 6.5, 6.5);
    p.setPen(QPen(color, 3.4, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    p.drawArc(QRectF(-12, -14, 24, 25), 180 * 16, 180 * 16);
    p.drawLine(QPointF(0, 11), QPointF(0, 18));
    p.drawLine(QPointF(-7, 18.5), QPointF(7, 18.5));
    p.restore();
}

// The button for searching by voice, where the page has one.
void CarScreen::paintSpeak(QPainter &p, const QColor &fill)
{
    const QRectF r = buttonRect(Speak);
    if (r.isEmpty())
        return;
    box(p, r, pressing(Speak) ? kPressed : fill, r.height() / 2);
    paintMicrophone(p, r.center(), r.height() * 0.5, m_accent);
}

void CarScreen::paintVoice(QPainter &p)
{
    const QRectF m = pageArea();
    paintHeader(p, navigating() ? tr("Search for a stop") : tr("Where to?"));
    const QPointF c(m.center().x(), m.top() + u(171));
    const bool listening = m_voice == Voice::Listening;
    p.setPen(Qt::NoPen);
    if (listening) { // grows with the voice
        p.setBrush(QColor(0xf2, 0xb5, 0x44, 60));
        const qreal r = u(78 + 24 * qBound(0.0, m_voiceLevel, 1.0));
        p.drawEllipse(c, r, r);
    }
    p.setBrush(pressing(Speak) ? kPressed : listening ? m_accent : kPanel);
    p.drawEllipse(c, u(72), u(72));
    paintMicrophone(p, c, u(72), listening ? kInk : m_voice == Voice::Idle ? m_accent : kFaint);

    const QString what = m_voiceFailed ? m_voiceText
                         : m_voice == Voice::Thinking ? tr("Thinking…")
                         : listening ? tr("Listening…") : tr("One moment…");
    const QRectF text(m.left() + u(20), m.top() + u(284), m.width() - u(40), u(44));
    paintText(p, text, what, 29, kText, true, Qt::AlignCenter);
    const QString more = m_voiceFailed ? tr("Tap the microphone to try again")
                         : !m_voiceText.isEmpty() ? m_voiceText
                         : listening ? tr("“Gas station”, “take me home” or a name and town") : QString();
    paintText(p, text.translated(0, u(44)), more, 22, m_voiceFailed || m_voiceText.isEmpty() ? kDim : m_accent, false, Qt::AlignCenter);
}

void CarScreen::paintResults(QPainter &p)
{
    const QRectF m = pageArea();
    paintHeader(p, m_nearby ? (navigating() ? tr("Along the route") : tr("Nearby")) : m_typed.trimmed());
    paintSpeak(p, kPanel);
    if (m_navigator->searching() || m_navigator->results().isEmpty())
        paintText(p, m, m_navigator->searching() ? tr("Searching…") : m_navigator->searchMessage(), 26, kDim, false, Qt::AlignCenter);
    const QVariantList shown = shownResults();
    for (int i = 0; i < shown.size(); ++i) {
        const QVariantMap place = shown[i].toMap();
        paintRow(p, buttonRect(Button(Result0 + i)), pressing(Button(Result0 + i)), kFaint, place.value(QStringLiteral("name")).toString(),
                 place.value(QStringLiteral("detail")).toString(), place.value(QStringLiteral("distance")).toString());
    }
    for (const Hit &h : m_hits) {
        if (h.button != MoreUp && h.button != MoreDown)
            continue;
        box(p, h.rect, pressing(h.button) ? kPressed : kPanel, u(16));
        const qreal d = h.button == MoreUp ? 1 : -1;
        const QPointF c = h.rect.center();
        p.setPen(QPen(h.enabled ? kText : kFaint, u(5), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(c + QPointF(-u(13), d * u(6)), c + QPointF(0, -d * u(6)));
        p.drawLine(c + QPointF(0, -d * u(6)), c + QPointF(u(13), d * u(6)));
    }
}

void CarScreen::paintTurn(QPainter &p, const QRectF &r, RouteStep::Turn turn, const QColor &color)
{
    using Turn = RouteStep::Turn;
    const qreal s = r.width() / 72;
    p.save();
    p.translate(r.center());
    p.scale(s, s);
    p.setPen(QPen(color, 9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const auto head = [&](const QPointF &tip, qreal degrees) { // an arrowhead; 0 points up
        p.save();
        p.translate(tip);
        p.rotate(degrees);
        p.drawPolyline(QPolygonF({QPointF(-13, 13), QPointF(0, 0), QPointF(13, 13)}));
        p.restore();
    };
    qreal angle = 0;
    switch (turn) {
    case Turn::SlightLeft: case Turn::KeepLeft: case Turn::RampLeft: angle = -40; break;
    case Turn::Left: angle = -90; break;
    case Turn::SharpLeft: angle = -135; break;
    case Turn::SlightRight: case Turn::KeepRight: case Turn::RampRight: case Turn::Merge: angle = 40; break;
    case Turn::Right: angle = 90; break;
    case Turn::SharpRight: angle = 135; break;
    default: break;
    }
    if (turn == Turn::Arrive) {
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        QPainterPath pin;
        pin.moveTo(0, 30);
        pin.cubicTo(-6, 12, -21, 8, -21, -9);
        pin.arcTo(QRectF(-21, -30, 42, 42), 180, -180);
        pin.cubicTo(21, 8, 6, 12, 0, 30);
        pin.addEllipse(QPointF(0, -9), 8, 8);
        p.drawPath(pin);
    } else if (turn == Turn::UTurn) {
        QPainterPath path(QPointF(16, 30));
        path.lineTo(16, -8);
        path.arcTo(QRectF(-16, -24, 32, 32), 0, 180);
        path.lineTo(-16, 20);
        p.drawPath(path);
        head(QPointF(-16, 22), 180);
    } else if (turn == Turn::Roundabout) {
        p.drawEllipse(QPointF(0, 2), 14, 14);
        p.drawLine(QPointF(0, 32), QPointF(0, 18));
        p.drawLine(QPointF(0, -13), QPointF(0, -28));
        head(QPointF(0, -30), 0);
    } else if (angle == 0) {
        p.drawLine(QPointF(0, 30), QPointF(0, -28));
        head(QPointF(0, -30), 0);
    } else {
        const qreal rad = qDegreesToRadians(angle);
        const QPointF bend(angle < 0 ? 12 : -12, qAbs(angle) > 90 ? -18 : qAbs(angle) == 90 ? -10 : 2);
        const QPointF tip = bend + QPointF(std::sin(rad), -std::cos(rad)) * 36;
        p.drawPolyline(QPolygonF({QPointF(bend.x(), 30), bend, tip}));
        head(tip, angle);
    }
    p.restore();
}

void CarScreen::paintArt(QPainter &p, const QRectF &r)
{
    QPainterPath clip;
    clip.addRoundedRect(r, u(14), u(14));
    if (!m_art.isNull() && m_np.available) {
        const QSize size = r.size().toSize();
        if (m_scaledArt.size() != size) {
            const QImage big = m_art.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
            m_scaledArt = big.copy((big.width() - size.width()) / 2, (big.height() - size.height()) / 2,
                                   size.width(), size.height());
        }
        p.save();
        p.setClipPath(clip);
        p.drawImage(r.topLeft(), m_scaledArt);
        p.restore();
        return;
    }
    p.fillPath(clip, QColor(0x2b, 0x37, 0x4b)); // a record
    const QPointF c = r.center();
    p.setPen(Qt::NoPen);
    p.setBrush(kInk);
    p.drawEllipse(c, r.width() * 0.36, r.width() * 0.36);
    p.setBrush(m_accent);
    p.drawEllipse(c, r.width() * 0.12, r.width() * 0.12);
    p.setBrush(kInk);
    p.drawEllipse(c, r.width() * 0.025, r.width() * 0.025);
}

void CarScreen::paintControl(QPainter &p, Button b)
{
    const Hit *h = nullptr;
    for (const Hit &i : m_hits)
        if (i.button == b)
            h = &i;
    if (!h)
        return;
    const QPointF c = h->rect.center();
    const bool main = b == PlayPause;
    const bool pressed = m_pressInside && m_pressed == b;
    const qreal r = qMin(h->rect.width(), h->rect.height()) / 2 - u(4);
    p.setPen(Qt::NoPen);
    if (main && h->enabled) {
        p.setBrush(pressed ? m_accent.darker(130) : m_accent);
        p.drawEllipse(c, r, r);
    } else if (pressed) {
        p.setBrush(QColor(255, 255, 255, 45));
        p.drawEllipse(c, r, r);
    }
    p.setBrush(!h->enabled ? kFaint : main ? kInk : kText);
    if (main && m_np.playing) {
        p.drawRoundedRect(QRectF(c.x() - r * 0.36, c.y() - r * 0.42, r * 0.24, r * 0.84), u(3), u(3));
        p.drawRoundedRect(QRectF(c.x() + r * 0.12, c.y() - r * 0.42, r * 0.24, r * 0.84), u(3), u(3));
    } else if (main) {
        p.drawPath(triangle(c.x() - r * 0.28, c.x() + r * 0.48, c.y(), r * 0.92));
    } else {
        const qreal d = b == Next ? 1 : -1;
        p.drawPath(triangle(c.x() - d * r * 0.5, c.x() + d * r * 0.02, c.y(), r * 0.72));
        p.drawPath(triangle(c.x() - d * r * 0.02, c.x() + d * r * 0.42, c.y(), r * 0.72));
        const qreal bx = c.x() + d * r * 0.47;
        p.drawRoundedRect(QRectF(bx - r * 0.05, c.y() - r * 0.36, r * 0.1, r * 0.72), u(2), u(2));
    }
}
