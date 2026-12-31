// Coachman — Android Auto projection for Sailfish OS
// SPDX-License-Identifier: GPL-3.0-or-later
#include "MapView.h"

#include "Task.h"

#include <QFontMetricsF>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {
constexpr int kNear = 1024;         // the ground's side in pixels, near us
constexpr int kFar = 1400;          // and further away, at half the detail
constexpr double kFarDetail = 0.5;
constexpr double kNearMargin = 170; // how far we may move before drawing it again
constexpr double kTilt = 45;        // degrees
constexpr double kEye = 800;        // pixels from the eye to the map

double scaleFor(double zoom) { return 512 * std::pow(2, zoom); }

double ease(double from, double to, double dt, double seconds)
{
    return from + (to - from) * (1 - std::exp(-dt / seconds));
}
} // namespace

double MapView::Camera::project(const QPointF &world, QPointF *screen) const
{
    const QPointF d = (world - center) * scale;
    const double x = d.x() * cosH + d.y() * sinH, y = d.x() * sinH - d.y() * cosH;
    const double w = 1 + k * y;
    if (w > 0.05)
        *screen = anchor + QPointF(x / w, -y * c / w) * unit;
    return w;
}

MapView::MapView(TileStore *tiles, const RouteFollower *follower, QObject *parent)
    : QObject(parent), m_tiles(tiles), m_follower(follower)
{
    m_pool.setMaxThreadCount(1);
    m_clock.start();
    connect(m_tiles, &TileStore::loaded, this, [this] {
        m_tilesChanged = true;
        emit changed();
    });
}

MapView::~MapView()
{
    m_pool.waitForDone();
}

void MapView::setStart(const LatLon &pos)
{
    if (m_hasFix || !pos.valid())
        return;
    m_fix = pos;
    m_pos = m_center = toWorld(pos);
    emit changed();
}

void MapView::setFix(const LatLon &pos, double accuracy, double course, double speed)
{
    const bool first = !m_hasFix;
    m_hasFix = true;
    m_fix = pos;
    m_accuracy = accuracy;
    m_fixTime = now();
    m_speed = qMax(0.0, speed);
    if (first || m_speed > 0.4 || (speed < 0 && distanceMetres(pos, fromWorld(m_pos)) > 3))
        m_movedTime = now();
    if (course >= 0 && m_speed > 1.5) // standing still, the course is noise
        m_course = course;
    m_fixAlong = m_follower->along();
    if (first || distanceMetres(pos, fromWorld(m_pos)) > 300) {
        m_pos = toWorld(pos);
        m_along = m_fixAlong;
        if (m_course >= 0)
            m_heading = m_course;
    }
    emit changed();
}

void MapView::routeChanged()
{
    m_fixAlong = m_along = m_follower->along();
    if (m_follower->active() || m_overview)
        recenter();
    emit changed();
}

bool MapView::moving() const
{
    if (now() - m_pokeTime < 1.5)
        return true;
    if (!m_hasFix)
        return m_busy || m_tiles->loading();
    return (now() - m_fixTime < 3 && now() - m_movedTime < 4) || now() - m_groundTime < 0.5;
}

double MapView::wantedZoom() const
{
    double zoom = m_speed < 1 && !m_follower->active() ? 15.8 : 17 - qBound(0.0, (m_speed - 8) / 22, 1.0) * 1.8;
    if (m_follower->active() && m_follower->metresToNext() < 200)
        zoom = qMax(zoom, 16.8);
    return zoom;
}

void MapView::advance()
{
    const double t = now();
    const double dt = m_lastFrame < 0 ? 0.05 : qBound(0.0, t - m_lastFrame, 1.0);
    m_lastFrame = t;
    const double ahead = qBound(0.0, t - m_fixTime, 2.0) * m_speed; // since the fix

    double heading = m_course >= 0 ? m_course : m_heading;
    const bool onRoute = m_follower->active() && m_follower->onRoute();
    if (onRoute) {
        m_along = ease(m_along, qMin(m_fixAlong + ahead, m_follower->route().metres()), dt, 0.35);
        const QPointF target = m_follower->route().at(m_along, &heading);
        m_pos = QPointF(ease(m_pos.x(), target.x(), dt, 0.15), ease(m_pos.y(), target.y(), dt, 0.15));
    } else if (m_hasFix) {
        QPointF target = toWorld(m_fix);
        if (m_course >= 0)
            target += QPointF(std::sin(radians(m_course)), -std::cos(radians(m_course))) * (ahead / worldMetres(m_fix.lat));
        m_pos = QPointF(ease(m_pos.x(), target.x(), dt, 0.35), ease(m_pos.y(), target.y(), dt, 0.35));
    }
    m_heading += turnAngle(m_heading, heading) * (1 - std::exp(-dt / 0.35));

    if (m_overview) {
        // Everything there is to see, north up and flat.
        QRectF box;
        const auto cover = [&](const QPointF &p) {
            const QRectF dot(p.x() - 1e-9, p.y() - 1e-9, 2e-9, 2e-9);
            box = box.isNull() ? dot : box.united(dot);
        };
        const auto coverRoute = [&](const Route &r, double from) {
            for (int i = r.segmentAt(from); i < r.line.size(); ++i)
                cover(r.line[i]);
        };
        for (const Route &r : m_choices)
            coverRoute(r, 0);
        if (m_choices.isEmpty() && m_follower->active())
            coverRoute(m_follower->route(), m_follower->along());
        cover(m_pos);
        const double scale = qMin((m_clear.width() - 60) / box.width(), (m_clear.height() - 90) / box.height());
        const double zoom = qBound(3.0, std::log2(qMax(1.0, scale) / 512), 16.0);
        const double t2 = 1 - std::exp(-dt / 0.25);
        // Glide only when it is not far, or the way there shows nothing.
        const bool jump = std::abs(zoom - m_zoom) > 2.5 || QLineF(m_center, box.center()).length() * scaleFor(m_zoom) > 1500;
        m_zoom = jump ? zoom : m_zoom + (zoom - m_zoom) * t2;
        m_center = jump ? box.center() : m_center + (box.center() - m_center) * t2;
        m_camHeading += turnAngle(m_camHeading, 0) * t2;
        m_tilt = ease(m_tilt, 0, dt, 0.15);
        return;
    }
    const bool driving = m_following && m_hasFix && (m_course >= 0 || onRoute);
    m_camHeading += turnAngle(m_camHeading, driving ? m_heading : m_following ? 0 : m_camHeading) * (1 - std::exp(-dt / 0.5));
    m_tilt = ease(m_tilt, driving ? 1 : 0, dt, 0.4);
    if (m_following) {
        m_center = m_pos;
        m_zoom = ease(m_zoom, qBound(11.0, wantedZoom() + m_userZoom, 18.0), dt, 0.8);
    }
}

void MapView::pan(const QPointF &pixels)
{
    if (m_overview) {
        m_overview = m_following = false; // from what is shown
        m_tilt = 0;
    } else if (m_following) {
        m_following = false;
        // Lay the map flat about the middle; tilted, a finger would not stay on its spot.
        m_center = m_pos;
        m_tilt = 0;
    }
    const double s = std::sin(radians(m_camHeading)), c = std::cos(radians(m_camHeading));
    const QPointF d = pixels / (m_unit * scaleFor(m_zoom));
    m_center -= QPointF(d.x() * c - d.y() * s, d.x() * s + d.y() * c);
    emit changed();
}

void MapView::zoomBy(double steps)
{
    if (m_overview)
        m_overview = m_following = false;
    if (m_following)
        m_userZoom = qBound(-5.0, m_userZoom + steps, 2.0);
    else
        m_zoom = qBound(9.0, m_zoom + steps, 18.0);
    emit changed();
}

void MapView::showOverview()
{
    m_overview = true;
    m_pokeTime = now();
    emit changed();
}

void MapView::setChoices(const QVector<Route> &routes, int chosen)
{
    m_choices = routes;
    m_chosen = chosen;
    m_pokeTime = now();
    emit changed();
}

void MapView::setDay(bool day)
{
    if (day == m_day)
        return;
    m_day = day;
    m_names.clear();
    m_recolor = true;
    emit changed();
}

void MapView::recenter()
{
    if (m_overview && m_zoom < 12) // too far to glide
        m_zoom = wantedZoom();
    m_overview = false;
    m_following = true;
    m_pokeTime = now();
    m_userZoom = 0;
    emit changed();
}

// ---- the ground ----

void MapView::updateGround(const Camera &cam)
{
    if (m_busy)
        return;
    // Look ahead, as there is more to see that way.
    const double tilt = m_tilt * 260 / cam.scale;
    const QPointF want = cam.center + QPointF(cam.sinH, -cam.cosH) * tilt;
    const double zoomOff = std::abs(m_zoom - m_groundZoom);
    const QPointF off = (want - m_near.center) * cam.scale;
    const bool moved = m_near.isNull() || std::hypot(off.x(), off.y()) > kNearMargin || zoomOff > 0.45;
    const bool more = m_tilesChanged && (m_near.missing || m_far.missing) && now() - m_groundTime > 0.4;
    const bool retry = (m_near.missing || m_far.missing) && now() - m_groundTime > 5;
    if (moved || more || retry || m_recolor)
        renderGround(m_zoom, want);
}

void MapView::renderGround(double zoom, const QPointF &center)
{
    struct Job
    {
        Ground ground;
        QHash<TileKey, TilePtr> tiles;
        double zoom, detail;
    };
    const auto make = [&](int pixels, double detail) {
        const auto job = QSharedPointer<Job>::create();
        job->zoom = zoom;
        job->detail = detail;
        job->ground.center = center;
        job->ground.scale = scaleFor(zoom) * detail;
        job->ground.image = QImage(pixels, pixels, QImage::Format_RGB32);
        for (const TileKey &k : tilesFor(center, job->ground.scale, pixels, zoom)) {
            if (const TilePtr tile = m_tiles->get(k))
                job->tiles.insert(k, tile);
            else
                ++job->ground.missing;
        }
        return job;
    };
    const auto near = make(kNear, 1), far = make(kFar, kFarDetail);
    m_busy = true;
    m_tilesChanged = false;
    m_recolor = false;
    const MapColors *colors = &this->colors();
    m_groundTime = now();
    m_groundZoom = zoom;
    Task::run(&m_pool, this,
              [near, far, colors] {
                  paintGround(&near->ground, near->tiles, near->zoom, near->detail, *colors);
                  paintGround(&far->ground, far->tiles, far->zoom, far->detail, *colors);
              },
              [this, near, far] {
                  m_near = near->ground;
                  m_far = far->ground;
                  m_busy = false;
                  emit changed();
              });
}

void MapView::warp(QImage *image, const QRect &area, const Camera &cam) const
{
    // Each row of the screen is a straight line on the ground, so within a row the place
    // to read from moves by the same step. Positions are 16.16 fixed point.
    struct Source
    {
        const uchar *bits;
        int stride, size;
        double x, y, ratio; // where cam.center is, and its pixels per camera pixel
    };
    const auto source = [&](const Ground &g) {
        const QPointF c = (cam.center - g.center) * g.scale + QPointF(g.image.width(), g.image.height()) / 2;
        return Source{g.image.constBits(), g.image.bytesPerLine(), g.image.width(), c.x(), c.y(), g.scale / cam.scale};
    };
    const Source sources[2] = {source(m_near), source(m_far)};
    const quint32 land = colors().land.rgb();

    for (int sy = area.top(); sy <= area.bottom(); ++sy) {
        quint32 *out = reinterpret_cast<quint32 *>(image->scanLine(sy)) + area.left();
        const double v = (cam.anchor.y() - sy) / cam.unit;
        const double y = v / qMax(0.02, cam.c - cam.k * v);
        const double w = (1 + cam.k * y) / cam.unit;
        const double x = (area.left() - cam.anchor.x()) * w;
        const double east = x * cam.cosH + y * cam.sinH, south = x * cam.sinH - y * cam.cosH;
        qint32 px[2], py[2], dx[2], dy[2];
        for (int i = 0; i < 2; ++i) {
            const double r = sources[i].ratio * 65536;
            // Far outside, any place outside will do; clamped, it cannot overflow.
            px[i] = qint32(qBound(-1.0e9, sources[i].x * 65536 + east * r, 1.0e9));
            py[i] = qint32(qBound(-1.0e9, sources[i].y * 65536 + south * r, 1.0e9));
            dx[i] = qint32(w * cam.cosH * r);
            dy[i] = qint32(w * cam.sinH * r);
        }
        for (int n = area.width(); n > 0; --n) {
            quint32 color = land;
            for (int i = 0; i < 2; ++i) {
                const Source &s = sources[i];
                const int ix = px[i] >> 16, iy = py[i] >> 16;
                if (uint(ix) >= uint(s.size - 1) || uint(iy) >= uint(s.size - 1))
                    continue;
                const quint32 *a = reinterpret_cast<const quint32 *>(s.bits + iy * s.stride) + ix;
                const quint32 *b = reinterpret_cast<const quint32 *>(reinterpret_cast<const uchar *>(a) + s.stride);
                const uint fx = uint(px[i] >> 8) & 255, fy = uint(py[i] >> 8) & 255;
                // Red and blue in one number, green in another.
                const quint32 rb0 = ((a[0] & 0xff00ff) * (256 - fx) + (a[1] & 0xff00ff) * fx) >> 8 & 0xff00ff;
                const quint32 rb1 = ((b[0] & 0xff00ff) * (256 - fx) + (b[1] & 0xff00ff) * fx) >> 8 & 0xff00ff;
                const quint32 g0 = ((a[0] & 0xff00) * (256 - fx) + (a[1] & 0xff00) * fx) >> 8 & 0xff00;
                const quint32 g1 = ((b[0] & 0xff00) * (256 - fx) + (b[1] & 0xff00) * fx) >> 8 & 0xff00;
                color = 0xff000000 | ((rb0 * (256 - fy) + rb1 * fy) >> 8 & 0xff00ff)
                        | ((g0 * (256 - fy) + g1 * fy) >> 8 & 0xff00);
                break;
            }
            *out++ = color;
            for (int i = 0; i < 2; ++i) {
                px[i] += dx[i];
                py[i] += dy[i];
            }
        }
    }
}

// ---- a frame ----

void MapView::paint(QImage *image, const QRectF &area, const QRectF &clear, double unit)
{
    m_unit = unit;
    m_clear = clear.size() / unit;
    advance();
    const double f = m_tilt;
    const QPointF low(clear.center().x(), clear.top() + clear.height() * 0.8);
    m_anchor = clear.center() + (low - clear.center()) * f;

    Camera cam;
    cam.center = m_center;
    cam.anchor = m_anchor;
    cam.heading = m_camHeading;
    cam.sinH = std::sin(radians(m_camHeading));
    cam.cosH = std::cos(radians(m_camHeading));
    cam.scale = scaleFor(m_zoom);
    cam.unit = unit;
    cam.c = std::cos(radians(kTilt * f));
    cam.k = std::sin(radians(kTilt * f)) / kEye;

    updateGround(cam);
    const QRect box = area.toAlignedRect().intersected(image->rect());
    if (m_near.isNull()) {
        QPainter(image).fillRect(box, colors().land);
    } else {
        warp(image, box, cam);
    }

    QPainter p(image);
    p.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    p.setClipRect(box);
    paintRoute(p, cam, area);
    paintNames(p, cam, clear);
    if (m_hasFix)
        paintPuck(p, cam);
}

void MapView::paintRoute(QPainter &p, const Camera &cam, const QRectF &area) const
{
    const QColor end(0xea, 0x43, 0x35);
    if (!m_choices.isEmpty()) {
        for (int i = 0; i < m_choices.size(); ++i)
            if (i != m_chosen)
                paintLine(p, cam, area, m_choices[i], 0, false);
        const Route &r = m_choices[qBound(0, m_chosen, m_choices.size() - 1)];
        paintLine(p, cam, area, r, 0, true);
        for (double stop : r.stops)
            paintPin(p, cam, r.at(stop), QColor(0xf2, 0xb5, 0x44));
        paintPin(p, cam, r.line.last(), end);
        return;
    }
    if (!m_follower->active())
        return;
    const Route &r = m_follower->route();
    paintLine(p, cam, area, r, m_follower->onRoute() ? m_along : m_follower->along(), true);
    for (double stop : r.stops)
        paintPin(p, cam, r.at(stop), QColor(0xf2, 0xb5, 0x44));
    paintPin(p, cam, r.line.last(), end);
}

void MapView::paintLine(QPainter &p, const Camera &cam, const QRectF &area, const Route &r, double from, bool chosen) const
{
    struct Point
    {
        QPointF at;
        double w;
        double along; // metres from the start, to look up traffic
    };
    QVector<Point> points;
    const QRectF reach = area.adjusted(-area.width(), -area.height(), area.width(), area.height());
    const auto add = [&](const QPointF &world, double along, bool must) {
        Point pt;
        pt.along = along;
        pt.w = cam.project(world, &pt.at);
        if (pt.w < 0.3)
            pt.w = -1; // behind us
        // From far away most points fall on the one before.
        else if (!must && !points.isEmpty() && points.last().w > 0
                 && (pt.at - points.last().at).manhattanLength() < 2.5 * cam.unit)
            return;
        points.append(pt);
    };
    add(m_choices.isEmpty() && m_follower->onRoute() ? m_pos : r.at(from), from, true);
    for (int i = r.segmentAt(from) + 1; i < r.line.size(); ++i)
        add(r.line[i], i < r.along.size() ? r.along[i] : from, i + 1 == r.line.size());
    const MapColors &c = colors();
    for (int pass = 0; pass < 2; ++pass) {
        QPen pen(chosen ? (pass ? c.route : c.routeEdge) : (pass ? c.other : c.otherEdge));
        pen.setCapStyle(Qt::RoundCap);
        for (int i = 0; i + 1 < points.size(); ++i) {
            const Point &a = points[i], &b = points[i + 1];
            if (a.w < 0 || b.w < 0 || !QRectF(a.at, b.at).normalized().adjusted(-1, -1, 1, 1).intersects(reach))
                continue;
            if (pass && chosen) { // the fill: tint it by live traffic, like other maps do
                const int level = r.congestionAt((a.along + b.along) / 2);
                pen.setColor(level >= 3 ? QColor(0xd6, 0x32, 0x1e)        // heavy: red
                                        : level == 2 ? QColor(0xe8, 0x82, 0x0c)  // orange
                                                     : level == 1 ? QColor(0xf2, 0xc2, 0x00) // slow: amber
                                                                  : c.route);               // clear
            }
            pen.setWidthF((m_overview ? (pass ? 6.5 : 9.5) : pass ? 11 : 15) * cam.unit / std::sqrt((a.w + b.w) / 2));
            p.setPen(pen);
            p.drawLine(a.at, b.at);
        }
    }
}

void MapView::paintPin(QPainter &p, const Camera &cam, const QPointF &world, const QColor &color) const
{
    QPointF end;
    if (cam.project(world, &end) <= 0.3)
        return;
    const double u = cam.unit;
    QPainterPath pin;
    pin.moveTo(end);
    pin.cubicTo(end + QPointF(-4, -14) * u, end + QPointF(-15, -18) * u, end + QPointF(-15, -30) * u);
    pin.arcTo(QRectF(end + QPointF(-15, -45) * u, QSizeF(30, 30) * u), 180, -180);
    pin.cubicTo(end + QPointF(15, -18) * u, end + QPointF(4, -14) * u, end);
    p.setPen(QPen(Qt::white, 2 * u));
    p.setBrush(color);
    p.drawPath(pin);
    p.setPen(Qt::NoPen);
    p.setBrush(Qt::white);
    p.drawEllipse(end + QPointF(0, -30) * u, 5 * u, 5 * u);
}

QImage MapView::nameImage(const QString &text, int pixels, bool shield)
{
    const QString key = text + QChar(shield ? 1 : 0) + QChar(pixels);
    const auto it = m_names.constFind(key);
    if (it != m_names.constEnd())
        return it.value();
    if (m_names.size() > 400)
        m_names.clear();
    QFont font;
    font.setPixelSize(pixels);
    font.setBold(true);
    const QFontMetricsF fm(font);
    const double pad = shield ? pixels * 0.35 : 3;
    QImage image(QSize(int(std::ceil(fm.width(text) + 2 * pad)), int(std::ceil(fm.height() + (shield ? 2 : 4)))),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    path.addText(pad, fm.ascent() + (shield ? 1 : 2), font, text);
    if (shield) {
        const QColor ink = MapColors::night().halo; // a shield is the same by day
        p.setPen(QPen(ink, 1));
        p.setBrush(QColor(0xe8, 0xec, 0xf2));
        p.drawRoundedRect(QRectF(image.rect()).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
        p.fillPath(path, ink);
    } else {
        p.strokePath(path, QPen(colors().halo, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(path, colors().label);
    }
    p.end();
    m_names.insert(key, image);
    return image;
}

void MapView::paintNames(QPainter &p, const Camera &cam, const QRectF &clear)
{
    struct Candidate
    {
        QString text;
        QPointF at;
        double angle;
        double importance;
        bool shield;
        int pixels;
    };
    QVector<Candidate> names;
    const auto roadSize = [&](int rank) { return qRound((rank >= VectorTile::Secondary ? 17 : 15) * cam.unit); };
    for (const TileKey &k : tilesFor(m_near.center, scaleFor(m_groundZoom), kNear, m_groundZoom)) {
        const TilePtr tile = m_tiles->get(k);
        if (!tile)
            continue;
        const double side = 1.0 / (1 << k.z);
        const QPointF corner(k.x * side, k.y * side);
        for (const VectorTile::RoadName &n : tile->names) {
            const bool big = n.rank >= VectorTile::Trunk;
            if ((m_zoom < 15 && !big) || (m_zoom < 16 && n.rank < VectorTile::Tertiary))
                continue;
            QPointF at, a, b;
            const QPointF world = corner + n.at * side;
            const double w = cam.project(world, &at);
            if (w < 0.6 || w > 1.7 || !clear.contains(at))
                continue;
            if (cam.project(world - n.along * side / 2, &a) < 0.3 || cam.project(world + n.along * side / 2, &b) < 0.3)
                continue;
            Candidate c;
            c.shield = big && !n.ref.isEmpty();
            c.text = c.shield || n.text.isEmpty() ? n.ref : n.text;
            c.at = at;
            c.pixels = roadSize(n.rank);
            const double length = std::hypot(b.x() - a.x(), b.y() - a.y());
            if (!c.shield && length < c.text.size() * c.pixels * 0.5)
                continue; // longer than its road
            c.angle = c.shield ? 0 : std::atan2(b.y() - a.y(), b.x() - a.x()) * 180 / M_PI;
            if (c.angle > 90)
                c.angle -= 180;
            if (c.angle < -90)
                c.angle += 180;
            c.importance = n.rank * 1000 + qMin(900.0, length);
            names.append(c);
        }
        for (const VectorTile::Place &pl : tile->places) {
            if ((m_zoom < 13 && pl.rank >= 400) || (m_zoom >= 13 && pl.rank < 300) || m_zoom > 16.5)
                continue;
            Candidate c;
            if (cam.project(corner + pl.at * side, &c.at) < 0.6 || !clear.contains(c.at))
                continue;
            c.text = pl.text;
            c.angle = 0;
            c.importance = 20000 - pl.rank;
            c.shield = false;
            c.pixels = qRound((pl.rank < 300 ? 20 : 16) * cam.unit);
            names.append(c);
        }
    }
    std::sort(names.begin(), names.end(), [](const Candidate &a, const Candidate &b) {
        return a.importance != b.importance ? a.importance > b.importance : a.text < b.text;
    });

    QVector<QRectF> taken;
    if (m_hasFix) {
        QPointF me;
        cam.project(m_pos, &me);
        taken.append(QRectF(me - QPointF(30, 30) * cam.unit, QSizeF(60, 60) * cam.unit));
    }
    QSet<QString> shown;
    for (const Candidate &c : names) {
        if (shown.size() >= 14)
            break;
        if (shown.contains(c.text))
            continue;
        const QImage image = nameImage(c.text, c.pixels, c.shield);
        QTransform t = QTransform::fromTranslate(c.at.x(), c.at.y()).rotate(c.angle);
        const QRectF rect(-image.width() / 2.0, -image.height() / 2.0, image.width(), image.height());
        const QRectF box = t.mapRect(rect).adjusted(-6, -6, 6, 6);
        const bool crowded = std::any_of(taken.constBegin(), taken.constEnd(),
                                         [&](const QRectF &o) { return o.intersects(box); });
        if (crowded || !clear.contains(box))
            continue;
        taken.append(box);
        shown.insert(c.text);
        p.setTransform(t);
        p.drawImage(rect.topLeft(), image);
    }
    p.resetTransform();
}

void MapView::paintPuck(QPainter &p, const Camera &cam) const
{
    QPointF at;
    if (cam.project(m_pos, &at) < 0.3)
        return;
    const double u = cam.unit;
    p.setPen(Qt::NoPen);
    if (now() - m_fixTime > 10) // it has been a while
        p.setOpacity(0.5);
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawEllipse(at + QPointF(0, 2) * u, 24 * u, 24 * u);
    p.setBrush(QColor(0x1a, 0x4b, 0xe8));
    p.drawEllipse(at, 22 * u, 22 * u);
    p.setBrush(Qt::white);
    if (m_course >= 0 || (m_follower->active() && m_follower->onRoute())) {
        p.translate(at);
        p.rotate(turnAngle(cam.heading, m_heading));
        QPainterPath arrow;
        arrow.moveTo(0, -13 * u);
        arrow.lineTo(9 * u, 10 * u);
        arrow.lineTo(0, 5 * u);
        arrow.lineTo(-9 * u, 10 * u);
        arrow.closeSubpath();
        p.drawPath(arrow);
        p.resetTransform();
    } else {
        p.drawEllipse(at, 8 * u, 8 * u);
    }
    p.setOpacity(1);
}
