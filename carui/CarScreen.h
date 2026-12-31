// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
//
// What the driver sees: draws Coachman's car screen into an image and turns
// touches and steering-wheel keys into signals. Needs only QtGui, so it also
// runs in the tests on a PC.
#pragma once

#include "Navigator.h"

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QObject>
#include <QRectF>
#include <QString>
#include <QVector>

class QPainter;
class QTimer;

struct NowPlaying
{
    bool available = false; // a music player is running
    bool playing = false;
    bool canNext = false;
    bool canPrevious = false;
    bool canSeek = false; // the player accepts seeking (drag the progress bar)
    bool canOpen = false; // none runs, but play can start one (named by player)
    bool opening = false;
    QString player;
    QString title;
    QString artist;
    QString album;
    qint64 lengthMs = 0;    // 0: unknown
    qint64 positionMs = -1; // when this was reported; -1: unknown

    bool operator==(const NowPlaying &o) const;
    bool operator!=(const NowPlaying &o) const { return !(*this == o); }
};

class CarScreen : public QObject
{
    Q_OBJECT
public:
    enum class Page { Home, Maps, Places, Keyboard, Results, Plan, Music, Voice, Phone, App };
    enum class Voice { Idle, Starting, Listening, Thinking };
    enum class Call { None, Incoming, Dialing, Active };
    enum class Touch { Down, Move, Up, Cancel };
    enum Button {
        None, NavHome, NavMaps, NavMusic, NavPhone, OpenMusic, Previous, PlayPause, Next,
        ZoomIn, ZoomOut, Recenter, Overview, Mute, WhereTo, EndRoute, OpenMap, Back,
        SearchField, Erase, Space, DoSearch, MoreUp, MoreDown, StartRoute, SwitchPlan,
        Speak, Answer, Reject, HangUp, MuteMic, PadErase, PadCall, TabKeys, TabPad, Space2, NavApp, OpenApp, HideKeys,
        // Each of these counts on from the first.
        Category0,
        Place0 = Category0 + 10,
        Result0 = Place0 + 10,
        Option0 = Result0 + 10,
        Key0 = Option0 + 10,
        Fav0 = Key0 + 40,  // the Phone list rows (favourites, or search matches)
        Pad0 = Fav0 + 10   // the twelve dial-pad keys: 1-9 * 0 #
    };

    explicit CarScreen(QObject *parent = nullptr);

    // The video size, the part of it the car hides (split between both sides), and
    // the size of the car's touch coordinates (0: same as the video).
    void setDisplay(const QSize &video, const QSize &margin, const QSize &touch);
    void setNowPlaying(const NowPlaying &np);
    void setArt(const QImage &art);
    void setNavigator(Navigator *navigator); // without one there is no map
    void setMenuAtBottom(bool on); // instead of on the left
    void setClockOnHome(bool on); // with the date
    void setAppForMaps(bool on);  // the app's page takes the place of the map and its pages
    void setMapOnHome(bool on);    // beside the music; or else a large clock and the music
    // The accent colour (buttons, highlights). Follows the phone's ambience; the dark
    // background stays, for readability while driving. Empty resets to the default brass.
    void setAccent(const QColor &c);
    QColor accent() const { return m_accent; }
    // A phone call: shows an interrupting overlay (incoming: answer/decline; active: hang
    // up/mute) over whatever is on screen. Call::None hides it.
    void setCall(Call state, const QString &name, const QString &number, bool muted);
    void setCallSeconds(int s);
    // An Android app with a page of its own: somebody else draws it there, and gets its
    // touches. Empty: no such page.
    void setApp(const QString &name);
    void setAppStatus(const QString &status); // shown until its picture is there
    // On its page, and beside the music on the home screen when it does the maps.
    bool showsApp() const { return m_call == Call::None && (m_page == Page::App || (m_page == Page::Home && dashApp())); }
    QRect appRect() const; // in the video, on even pixels
    // Keys over the lower half of its page: Android has no keyboard to offer there. On the
    // home screen this opens the page. The app's own menu button shows and hides them too.
    void setAppKeyboard(bool on);
    bool appKeyboard() const { return m_appKeys; }
    QImage appOverlay();   // all the rest; transparent where the app is
    void setCallPhoto(const QImage &photo); // the caller's contact photo, or a null image for none
    struct Contact
    {
        QString name;
        QString number;
    };
    void setFavorites(const QVector<Contact> &favorites);     // the Phone list when nothing is typed
    void setContactMatches(const QVector<Contact> &matches);  // the Phone list while searching/dialling

    // The search by voice: what it is doing, its outcome, and how loud the speaker is (0…1).
    void setVoice(Voice voice);
    void setVoiceLevel(double level);
    void setHeard(const QString &soFar);
    void voiceDone(const QString &text);
    void voiceFailed(const QString &message);

    void paint(QImage *image); // image: video size, Format_RGB32
    void touch(Touch phase, int x, int y);
    bool key(int androidKeycode, bool down); // false: not a key we use
    void tick(); // about once a second

    Page page() const { return m_page; }
    void setPage(Page page);
    QRectF buttonRect(Button b) const; // in video coordinates; empty if not shown

signals:
    void changed(); // paint again
    void appTouch(CarScreen::Touch phase, const QPointF &p); // from the page's corner
    void appBack();
    void appType(const QString &text);
    void appErase();
    void appEnter();
    void playPause();
    void next();
    void previous();
    void voiceStart();
    void voiceFinish(); // the driver is done speaking
    void voiceCancel();
    void answerCall();
    void rejectCall();
    void hangUpCall();
    void toggleCallMute();
    void phoneOpened();              // the Phone page was opened: refresh the favourites
    void dialQueryChanged(const QString &query); // the dial-pad input changed: find matching contacts
    void dialNumber(const QString &number);
    void seekRequested(qint64 positionMs); // the user dragged the progress bar to here

private:
    struct Hit
    {
        Button button;
        QRectF rect;
        bool enabled;
    };

    void layout();
    Button hit(const QPointF &p) const;
    void activate(Button b);
    qint64 positionMs() const;
    bool showsProgress() const;
    qreal u(qreal v) const { return v * m_unit; } // 480ths of the visible height

    void paintRail(QPainter &p);
    void paintHome(QPainter &p);
    void paintMusic(QPainter &p);
    void paintMaps(QImage *image);
    void paintDash(QImage *image);
    void paintPlaces(QPainter &p);
    void paintKeyboard(QPainter &p);
    void paintResults(QPainter &p);
    void paintPlan(QImage *image);
    void paintHeader(QPainter &p, const QString &title);
    void paintRow(QPainter &p, const QRectF &r, bool pressed, const QColor &dot, const QString &name,
                  const QString &detail, const QString &right);
    void paintVoice(QPainter &p);
    void paintCall(QPainter &p);
    void paintPhone(QPainter &p);
    const QVector<Contact> &phoneList() const { return m_dial.isEmpty() ? m_favorites : m_matches; }
    void clearPick() { m_pickNumber.clear(); m_pickName.clear(); }     // forget the tapped contact
    QString dialTarget() const { return m_pickNumber.isEmpty() ? m_dial.trimmed() : m_pickNumber; }
    bool canDial() const { return !dialTarget().isEmpty(); }
    void paintMicrophone(QPainter &p, const QPointF &c, qreal size, const QColor &color);
    void paintSpeak(QPainter &p, const QColor &fill);
    void paintSign(QPainter &p, const QPointF &o, qreal scale, const QColor &color);
    void paintLoupe(QPainter &p, const QPointF &c, const QColor &color);
    void paintLanes(QPainter &p, const QRectF &r, const QVector<RouteStep::Lane> &lanes);
    void paintSpeed(QPainter &p, const QPointF &bottomRight, const NavState &nav);
    void paintCredit(QPainter &p, const QRectF &area);
    void box(QPainter &p, const QRectF &r, const QColor &c, qreal radius);
    bool pressing(Button b) const { return m_pressInside && m_pressed == b; }
    QRectF dashSide() const; // of the home screen: the clock and the music, beside the map
    bool showsMap() const;
    bool canType() const;
    void openPlan(const QVariantMap &place, bool asStop);
    QVariantList shownResults() const;
    void paintTurn(QPainter &p, const QRectF &r, RouteStep::Turn turn, const QColor &color);
    int paintWrapped(QPainter &p, const QRectF &r, const QString &text, qreal size, const QColor &color, int lines);
    QRectF menuArea() const;
    QRectF pageArea() const; // all but the menu
    bool ownMaps() const { return !m_appForMaps || m_appName.isEmpty(); }
    void leaveMaps(); // when they are off
    bool dashApp() const { return m_navigator && m_mapOnHome && !ownMaps(); } // or the app
    bool dash() const { return m_navigator && m_mapOnHome && ownMaps(); } // the home screen has the map
    int rows() const { return m_menuAtBottom ? 4 : 5; }      // of results at a time
    bool navigating() const { return m_navigator && m_navigator->navigating(); }
    QString headline() const;
    QString subline() const;
    void paintArt(QPainter &p, const QRectF &r);
    void layoutPages();
    void paintControl(QPainter &p, Button b);
    void paintText(QPainter &p, const QRectF &r, const QString &text, qreal size, const QColor &color,
                   bool bold = false, int align = Qt::AlignLeft | Qt::AlignVCenter);

    QSize m_video{800, 480};
    QSize m_touchSize;
    int m_touchMaxX = 0, m_touchMaxY = 0; // largest raw tap seen this connection, to tell the touch space
    QRectF m_area; // the visible part
    qreal m_unit = 1;
    bool m_menuAtBottom = false;
    bool m_mapOnHome = true;
    bool m_clockOnHome = true;
    bool m_appForMaps = false;
    QString m_appName, m_appStatus;
    bool m_appTouching = false;
    bool m_appKeys = false;
    QRectF appKeysRect() const; // empty while hidden
    void paintAppKeys(QPainter &p);
    Page m_page = Page::Home;
    QVector<Hit> m_hits;
    Button m_pressed = None;
    bool m_pressInside = false;
    NowPlaying m_np;
    QElapsedTimer m_npSince;
    QImage m_art;
    QImage m_scaledArt;
    int m_minute = -1;
    Navigator *m_navigator = nullptr;
    QTimer *m_frame;       // paints a moving map
    bool m_panning = false;
    QString m_typed;
    bool m_nearby = false;   // the results are from a category
    int m_firstResult = 0;
    Page m_planFrom = Page::Places;
    Page m_voiceFrom = Page::Maps;
    Voice m_voice = Voice::Idle;
    double m_voiceLevel = 0;
    QString m_voiceText; // heard so far, or what went wrong
    bool m_voiceFailed = false;
    void speakPressed();
    QPointF m_panFrom;
    QColor m_accent{0xf2, 0xb5, 0x44}; // brass by default; the phone's ambience may replace it
    Call m_call = Call::None;
    QString m_callName, m_callNumber;
    QImage m_callPhoto; // the caller's contact photo, null when there is none
    bool m_callMuted = false;
    int m_callSeconds = 0;
    QVector<Contact> m_favorites;
    QVector<Contact> m_matches; // contacts matching the typed query
    QString m_dial;             // the number/name typed on the Phone page
    // A contact tapped in the list: it is only highlighted and shown, never dialled on the
    // tap. Dialling happens solely on the Call button (this number, or else the typed one).
    QString m_pickNumber;
    QString m_pickName;
    bool m_phoneKeyboard = true; // Phone page tab: true = letter keyboard (search), false = dial pad
    // Scrolling of the Phone contact list (drag with a finger, or the up/down arrows).
    qreal m_phoneScroll = 0;    // pixels the list is scrolled down by
    qreal m_phoneScrollMax = 0; // the most it can scroll (0 = fits, no scrolling)
    qreal m_phoneRowH = 0;      // one row's height (pitch), for paging and hit mapping
    int m_phoneBase = 0;        // contact index drawn in the first visible row slot
    QRectF m_phoneListRect;     // the list viewport, for drag hit-testing
    bool m_listMaybe = false;   // a touch began in the list (may become a drag)
    bool m_listDragging = false;
    QPointF m_dragFrom;
    qreal m_dragStartScroll = 0;
    // Scrubbing the music progress bar: its touch area (set while painting), whether a drag
    // is under way, and where it points.
    QRectF m_seekRect;
    bool m_scrubbing = false;
    qint64 m_scrubMs = 0;
};
