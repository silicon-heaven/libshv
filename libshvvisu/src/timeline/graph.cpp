#include <shv/visu/timeline/channelprobe.h>
#include <shv/visu/timeline/graphwidget.h>
#include <shv/visu/timeline/graphmodel.h>

#include <shv/core/exception.h>
#include <shv/coreqt/log.h>
#include <shv/chainpack/rpcvalue.h>

#include <QAbstractTextDocumentLayout>
#include <QDateTime>
#include <QFontMetrics>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSettings>

#ifdef WITH_SHV_SVG
#include <QSvgGenerator>
#endif

#include <algorithm>
#include <cmath>

namespace shv::visu::timeline {

static const QString USER_PROFILES_KEY = QStringLiteral("userProfiles");
static const QString SITES_KEY = QStringLiteral("sites");
static const QString VIEWS_KEY = QStringLiteral("channelViews");

const QString Graph::DEFAULT_USER_PROFILE = QStringLiteral("default");

namespace {
constexpr int VALUE_NOT_AVAILABLE_Y = std::numeric_limits<int>::max();

bool isValueNotAvailable(int y)
{
	return y == VALUE_NOT_AVAILABLE_Y;
}

timemsec_t floorMod(timemsec_t a, timemsec_t b)
{
	const timemsec_t r = a % b;
	return r < 0 ? r + b : r;
}

QFont timelineDateFont(const QFont &font)
{
	constexpr double DATE_FONT_SCALE = 0.8;
	QFont ret = font;
	if (font.pointSizeF() > 0) {
		ret.setPointSizeF(font.pointSizeF() * DATE_FONT_SCALE);
	}
	else if (font.pixelSize() > 0) {
		ret.setPixelSize(std::max(1, qRound(font.pixelSize() * DATE_FONT_SCALE)));
	}
	return ret;
}
}

//==========================================
// Graph::GraphStyle
//==========================================
void Graph::Style::init(QWidget *widget)
{
	const QFont& f = widget->font();
	setFont(f);
	QFontMetrics fm(f, widget);
	setUnitSize(fm.lineSpacing());
}

//==========================================
// Graph
//==========================================
Graph::DataRect::DataRect() = default;
Graph::DataRect::DataRect(const XRange &xr, const YRange &yr)
	: xRange(xr), yRange(yr)
{
}

bool Graph::DataRect::isValid() const
{
	return xRange.isValid() && yRange.isValid();
}

Graph::Graph(QObject *parent)
	: QObject(parent)
{
#if QT_CONFIG(timezone)
	m_timeZone = QTimeZone::utc();
#endif
}

Graph::~Graph()
{
	clearChannels();
}

const Graph::Style& Graph::effectiveStyle() const
{
	return  m_style;
}

void Graph::setModel(GraphModel *model)
{
	if(m_model)
		m_model->disconnect(this);
	m_model = model;
}

GraphModel *Graph::model() const
{
	return m_model;
}

void Graph::setSettingsUserName(const QString &user)
{
	m_settingsUserName = user;
}

#if QT_CONFIG(timezone)
void Graph::setTimeZone(const QTimeZone &tz)
{
	shvDebug() << "set timezone:" << tz.id();
	m_timeZone = tz;
	clearGraphCache();
	emit presentationDirty(QRect());
}

QTimeZone Graph::timeZone() const
{
	return m_timeZone;
}
#endif

void Graph::createChannelsFromModel(shv::visu::timeline::Graph::SortChannels sorted)
{
	clearChannels();
	if(!m_model)
		return;

	QList<qsizetype> model_ixs;
	if(sorted == SortChannels::Yes) {
		// sort channels alphabetically
		QMap<QString, qsizetype> path_to_model_index;
		for (qsizetype i = 0; i < m_model->channelCount(); ++i) {
			QString shv_path = m_model->channelShvPath(i);
			path_to_model_index[shv_path] = i;
		}
		model_ixs = path_to_model_index.values();
	}
	else {
		for (qsizetype i = 0; i < m_model->channelCount(); ++i) {
			model_ixs << i;
		}
	}
	for(auto model_ix : model_ixs) {
		appendChannel(model_ix);
	}

	resetRanges(ResetRanges::All);
	setChannelFilter(std::nullopt);
}

void Graph::resetRanges(Graph::ResetRanges ranges)
{
	if(!m_model)
		return;
	XRange x_range;
	for (qsizetype channel_ix = 0; channel_ix < channelCount(); ++channel_ix) {
		GraphChannel *ch = channelAt(channel_ix);
		auto model_ix = ch->modelIndex();
		YRange yrange = m_model->yRange(model_ix);
		if(yrange.isEmpty()) {
			if(yrange.max > 1)
				yrange = YRange{0, yrange.max};
			else if(yrange.max < -1)
				yrange = YRange{yrange.max, 0};
			else if(yrange.max < 0)
				yrange = YRange{-1, 0};
			else
				yrange = YRange{0, 1};
		}
		x_range = x_range.united(m_model->xRange(model_ix));
		if (ranges == ResetRanges::All || ranges == ResetRanges::YRanges) {
			setYRange(channel_ix, yrange);
		}
	}
	if (ranges == ResetRanges::All || ranges == ResetRanges::XRange) {
		setXRange(x_range);
	}
}

qsizetype Graph::channelCount() const
{
	return  m_channels.count();
}

void Graph::clearChannels()
{
	qDeleteAll(m_channels);
	m_channels.clear();
}

GraphChannel *Graph::appendChannel(qsizetype model_index, bool check_model_size)
{
	if(check_model_size && (model_index < 0 || model_index >= m_model->channelCount())) {
		SHV_EXCEPTION("Invalid model index: " + std::to_string(model_index));
	}
	auto *ch = new GraphChannel(this);
	ch->setModelIndex(model_index);
	m_channels.append(ch);
	return ch;
}

shv::visu::timeline::GraphChannel *Graph::channelAt(qsizetype ix, bool throw_exc)
{
	if(ix < 0 || ix >= m_channels.count()) {
		if(throw_exc)
			SHV_EXCEPTION("Index out of range.");
		return nullptr;
	}
	return m_channels[ix];
}

const GraphChannel *Graph::channelAt(qsizetype ix, bool throw_exc) const
{
	if(ix < 0 || ix >= m_channels.count()) {
		if(throw_exc)
			SHV_EXCEPTION("Index out of range.");
		return nullptr;
	}
	return m_channels[ix];
}

shv::core::utils::ShvTypeDescr::Type Graph::channelTypeId(qsizetype ix) const
{
	if(!m_model)
		SHV_EXCEPTION("Graph model is NULL");
	const GraphChannel *ch = channelAt(ix);
	return m_model->channelInfo(ch->modelIndex()).typeDescr.type();
}

void Graph::moveChannel(qsizetype channel, qsizetype new_pos)
{
	if (channel > new_pos) {
		m_channels.insert(new_pos, m_channels.takeAt(channel));
	}
	else {
		m_channels.insert(new_pos - 1, m_channels.takeAt(channel));
	}
	emit presentationDirty(QRect());
	emit layoutChanged();
}

void Graph::showAllChannels()
{
	setChannelFilter(std::nullopt);
}

QSet<QString> Graph::channelPaths()
{
	QSet<QString> ret;

	for (const auto &ch: m_channels) {
		ret.insert(ch->shvPath());
	}

	return ret;
}

QMap<QString, QStringList> Graph::localizedChannelPaths()
{
	QMap<QString, QStringList> ret;

	for (const auto &ch: m_channels) {
		ret[ch->shvPath()] = m_model->channelInfo(ch->modelIndex()).localizedShvPath;
	}

	return ret;
}

QSet<QString> Graph::flatChannels()
{
	QSet<QString> ret;

	for (const auto &ch: m_channels) {
		if(isChannelFlat(ch)) {
			ret.insert(ch->shvPath());
		}
	}

	return ret;
}

bool Graph::isChannelFlat(GraphChannel *ch)
{
	YRange yrange = m_model->yRange(ch->modelIndex());
	return yrange.isEmpty();
}

void Graph::setChannelFilter(const std::optional<shv::visu::timeline::ChannelFilter> &filter)
{
	m_channelFilter = filter;

	emit layoutChanged();
	emit channelFilterChanged();
}

const std::optional<ChannelFilter>& Graph::channelFilter() const
{
	return m_channelFilter;
}

void Graph::setChannelVisible(qsizetype channel_ix, bool is_visible)
{
	GraphChannel *ch = channelAt(channel_ix);

	if (!m_channelFilter && !is_visible) {
		m_channelFilter = ChannelFilter(channelPaths());
	}

	if (m_channelFilter) {
		if (is_visible) {
			m_channelFilter.value().addPermittedPath(ch->shvPath());
		}
		else {
			m_channelFilter.value().removePermittedPath(ch->shvPath());
		}
	}

	emit layoutChanged();
	emit channelFilterChanged();
}

void Graph::setChannelMaximized(qsizetype channel_ix, bool is_maximized)
{
	GraphChannel *ch = channelAt(channel_ix);
	ch->setMaximized(is_maximized);
	emit layoutChanged();
}

ChannelProbe *Graph::channelProbe(qsizetype channel_ix, timemsec_t time)
{
	ChannelProbe *probe = nullptr;

	for (ChannelProbe *p: m_channelProbes) {
		if (p->channelIndex() == channel_ix) {
			if ((probe == nullptr) || (qAbs(p->currentTime()-time) < (qAbs(probe->currentTime()-time))))
				probe = p;
		}
	}

	return probe;
}

ChannelProbe *Graph::addChannelProbe(qsizetype channel_ix, timemsec_t time)
{
	auto *probe = new ChannelProbe(this, channel_ix, time);
	m_channelProbes.push_back(probe);
	return probe;
}

void Graph::removeChannelProbe(ChannelProbe *probe)
{
	m_channelProbes.removeOne(probe);
	probe->deleteLater();
}

void Graph::setYAxisVisible(bool is_visible)
{
	m_style.setYAxisVisible(is_visible);
	emit layoutChanged();
}

bool Graph::isYAxisVisible() const
{
	return 	m_style.isYAxisVisible();
}

timemsec_t Graph::miniMapPosToTime(int pos) const
{
	auto pos2time = posToTimeFn(QPoint{m_layout.miniMapRect.left(), m_layout.miniMapRect.right()}, xRange());
	return pos2time? pos2time(pos): 0;
}

int Graph::miniMapTimeToPos(timemsec_t time) const
{
	auto time2pos = timeToPosFn(xRange(), WidgetRange{m_layout.miniMapRect.left(), m_layout.miniMapRect.right()});
	return time2pos? time2pos(time): 0;
}

timemsec_t Graph::posToTime(int pos) const
{
	int p = pos;
	if (m_model->xAxisType() == GraphModel::XAxisType::Histogram) {
		p += (timeToPos(1) - timeToPos(0)) / 2;
	}
	auto pos2time = posToTimeFn(QPoint{m_layout.xAxisRect.left(), m_layout.xAxisRect.right()}, xRangeZoom());
	return pos2time? pos2time(p): 0;
}

int Graph::timeToPos(timemsec_t time) const
{
	auto time2pos = timeToPosFn(xRangeZoom(), WidgetRange{m_layout.xAxisRect.left(), m_layout.xAxisRect.right()});
	return time2pos? time2pos(time): 0;
}

Sample Graph::timeToSample(qsizetype channel_ix, timemsec_t time) const
{
	GraphModel *m = model();
	const GraphChannel *ch = channelAt(channel_ix);
	qsizetype model_ix = ch->modelIndex();
	auto ix1 = m->lessOrEqualTimeIndex(model_ix, time);
	if(!ix1) {
		return Sample();
	}

	if (m_model->xAxisType() == GraphModel::XAxisType::Histogram) {
		return m->sampleAt(model_ix, ix1.value());
	}

	int interpolation = ch->m_effectiveStyle.interpolation();
	if(interpolation == GraphChannel::Style::Interpolation::None) {
		Sample s = m->sampleAt(model_ix, ix1.value());
		if(s.time == time)
			return s;
	}
	else if(interpolation == GraphChannel::Style::Interpolation::Stepped) {
		Sample s = m->sampleAt(model_ix, ix1.value());
		s.time = time;
		return s;
	}
	else if(interpolation == GraphChannel::Style::Interpolation::Line) {
		auto ix2 = ix1.value() + 1;
		if(ix2 >= m->count(model_ix))
			return Sample();
		Sample s1 = m->sampleAt(model_ix, ix1.value());
		Sample s2 = m->sampleAt(model_ix, ix2);
		if(shv::coreqt::Utils::isValueNotAvailable(s1.value)) {
			s1.time = time;
			return s1;
		}
		if(shv::coreqt::Utils::isValueNotAvailable(s2.value)) {
			s1.time = time;
			return s1;
		}
		if(s1.time == s2.time)
			return Sample();
		double d = s1.value.toDouble() + static_cast<double>(time - s1.time) * (s2.value.toDouble() - s1.value.toDouble()) / static_cast<double>(s2.time - s1.time);
		return Sample(time, d);
	}

	return Sample();
}

Sample Graph::timeToPreviousSample(qsizetype channel_ix, timemsec_t time) const
{
	GraphModel *m = model();
	const GraphChannel *ch = channelAt(channel_ix);
	qsizetype model_ix = ch->modelIndex();
	auto ix1 = m->lessOrEqualTimeIndex(model_ix, time);
	if(!ix1) {
		return Sample();
	}

	return m->sampleAt(model_ix, ix1.value());
}

Sample Graph::posToData(const QPoint &pos) const
{
	auto ch_ix = posToChannel(pos);
	if(!ch_ix)
		return Sample();

	const GraphChannel *ch = channelAt(ch_ix.value());
	auto point2data = pointToDataFn(ch->graphDataGridRect(), DataRect{xRangeZoom(), ch->yRangeZoom()});
	return point2data? point2data(pos): Sample();
}

QPoint Graph::dataToPos(qsizetype ch_ix, const Sample &s) const
{
	const GraphChannel *ch = channelAt(ch_ix);
	auto data2point = dataToPointFn(DataRect{xRangeZoom(), ch->yRangeZoom()}, ch->graphDataGridRect(), xRange());
	return data2point? data2point(s, channelTypeId(ch_ix)): QPoint();
}

Graph::CrossHairPos Graph::crossHairPos() const
{
	return m_state.crossHairPos;
}

void Graph::setCrossHairPos(const Graph::CrossHairPos &pos)
{
	m_state.crossHairPos = pos;
	QRect dirty_rect;
	for (qsizetype i = 0; i < channelCount(); ++i) {
		const GraphChannel *ch = channelAt(i, !shv::core::Exception::Throw);
		if(ch) {
			const QRect r = ch->graphDataGridRect();
			if(r.top() < m_layout.xAxisRect.top())
				dirty_rect = dirty_rect.united(r);
		}
	}
	dirty_rect = dirty_rect.united(m_layout.xAxisRect);
	emit presentationDirty(dirty_rect);
}

std::optional<timemsec_t> Graph::currentTime() const
{
	return m_state.currentTime;
}

void Graph::setCurrentTime(std::optional<timemsec_t> new_time)
{
	if(new_time && !xRange().contains(new_time.value())) {
		shvWarning() << "Current time is outside the visible graph range";
		return;
	}

	auto dirty_rect = [this](std::optional<timemsec_t> time) {
		QRect r;
		if(time) {
			r = m_layout.rect;
			r.setX(timeToPos(time.value()));
			r.adjust(-10, 0, 10, 0);
		}
		return r;
	};
	emit presentationDirty(dirty_rect(m_state.currentTime));
	m_state.currentTime = new_time;

	if(new_time && !xRangeZoom().contains(new_time.value())) {
		const timemsec_t half_interval = xRangeZoom().interval() / 2;
		setXRangeZoom({new_time.value() - half_interval, new_time.value() + half_interval});
		emit presentationDirty(rect());
		return;
	}
	emit presentationDirty(dirty_rect(m_state.currentTime));
	emit presentationDirty(m_layout.xAxisRect);
}

void Graph::setSelectionRect(const QRect &rect)
{
	m_state.selectionRect = rect;
}

QRect Graph::selectionRect() const
{
	return m_state.selectionRect;
}

std::optional<qsizetype> Graph::posToChannel(const QPoint &pos) const
{
	for (qsizetype i = 0; i < channelCount(); ++i) {
		const GraphChannel *ch = channelAt(i);
		const QRect r = ch->graphAreaRect();
		if(r.contains(pos)) {
			return i;
		}
	}
	return {};
}

std::optional<qsizetype> Graph::posToChannelHeader(const QPoint &pos) const
{
	if ((m_layout.cornerCellRect.contains(pos)) || (m_layout.cornerCellRect.right() < pos.x())) {
		return {};
	}

	auto channels = visibleChannels();
	for (qsizetype i = 0; i < channels.count(); ++i) {
		const GraphChannel *ch = channelAt(channels[i]);
		if (ch->verticalHeaderRect().contains(pos) || (isYAxisVisible() && ch->yAxisRect().contains(pos))) {
			return channels[i];
		}
	}

	return {};
}

XRange Graph::xRange() const
{
	return m_state.xRange;
}
XRange Graph::xRangeZoom() const
{
	return m_state.xRangeZoom;
}

void Graph::setXRange(const XRange &r, bool keep_zoom)
{
	const auto old_r = m_state.xRange;
	m_state.xRange = r;
	if(!m_state.xRangeZoom.isValid() || !keep_zoom) {
		m_state.xRangeZoom = m_state.xRange;
	}
	else {
		if(m_state.xRangeZoom.max == old_r.max) {
			const auto old_zr = m_state.xRangeZoom;
			m_state.xRangeZoom = m_state.xRange;
			m_state.xRangeZoom.min = m_state.xRangeZoom.max - old_zr.interval();
		}
	}
	sanityXRangeZoom();
	makeXAxis();
	clearMiniMapCache();
	clearGraphCache();
	emit presentationDirty(rect());
}

void Graph::setXRangeZoom(const XRange &r)
{
	if (r == m_state.xRangeZoom) {
		return;
	}
	XRange prev_r = m_state.xRangeZoom;
	XRange new_r = r;
	if(!m_state.xRange.contains(new_r.min)) {
		new_r.min = m_state.xRange.min;
	}
	if(!m_state.xRange.contains(new_r.max)) {
		new_r.max = m_state.xRange.max;
	}
	if(prev_r.max < new_r.max && prev_r.interval() == new_r.interval()) {
		/// if zoom is just moved right (not scaled), snap to xrange max
		const auto diff = m_state.xRange.max - new_r.max;
		if(diff < m_state.xRange.interval() / 20) {
			new_r.min += diff;
			new_r.max += diff;
		}
	}
	m_state.xRangeZoom = new_r;
	clearGraphCache();
	makeXAxis();
}

void Graph::resetXZoom()
{
	setXRangeZoom(xRange());
}

void Graph::setYRange(qsizetype channel_ix, const YRange &r)
{
	GraphChannel *ch = channelAt(channel_ix);

	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix;
		return;
	}

	ch->m_state.yRange = r;
	resetYZoom(channel_ix);
}

void Graph::enlargeYRange(qsizetype channel_ix, double step)
{
	GraphChannel *ch = channelAt(channel_ix);

	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix;
		return;
	}

	YRange r = ch->m_state.yRange;
	r.min -= step;
	r.max += step;
	setYRange(channel_ix, r);
}

YRange Graph::yRangeZoom(qsizetype channel_ix) const
{
	auto *ch = channelAt(channel_ix);

	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix;
		return {};
	}

	return ch->m_state.yRangeZoom;
}

void Graph::setYRangeZoom(qsizetype channel_ix, const YRange &r)
{
	GraphChannel *ch = channelAt(channel_ix);

	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix;
		return;
	}

	if (r == ch->m_state.yRangeZoom) {
		return;
	}
	ch->m_state.yRangeZoom = r;
	clearGraphCache();
	makeYAxis(channel_ix);
}

void Graph::resetYZoom(qsizetype channel_ix)
{
	GraphChannel *ch = channelAt(channel_ix);

	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix;
		return;
	}

	setYRangeZoom(channel_ix, ch->yRange());
}

void Graph::zoomYtoFit(qsizetype channel_ix)
{
	auto range = model()->yRange(channel_ix);
	setYRangeZoom(channel_ix, range);
}

void Graph::zoomToSelection(shv::visu::timeline::Graph::ZoomType zoom_type)
{
	shvLogFuncFrame();
	auto r = selectionRect().normalized();
	auto channel_ix = posToChannel(r.topLeft());
	if (!channel_ix) {
		shvWarning() << "Invalid channel on selection top left x:" << r.topLeft().x() << "y:" << r.topLeft().y();
		return;
	}
	const GraphChannel *ch = channelAt(channel_ix.value());
	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix.value();
		return;
	}

	auto new_zoom = ZoomRange {
		.xRange = xRangeZoom(),
		.yRange = yRangeZoom(channel_ix.value()),
		.channelIx = channel_ix.value()
	};


	auto set_x_zoom = [r, &new_zoom, this]() {
		if (r.width() == 0) {
			return;
		}
		XRange xrange(posToTime(r.left()), posToTime(r.right()));
		new_zoom.xRange = xrange.normalized();
	};
	auto set_y_zoom = [r, ch, &new_zoom]() {
		if (r.height() == 0) {
			return;
		}
		YRange yrange(ch->posToValue(r.top()), ch->posToValue(r.bottom()));
		new_zoom.yRange = yrange.normalized();
	};

	switch (zoom_type) {
	case ZoomType::Horizontal:
		set_x_zoom();
		break;
	case ZoomType::Vertical:
		set_y_zoom();
		break;
	case ZoomType::ZoomToRect:
		set_y_zoom();
		set_x_zoom();
		break;
	}

	pushZoomRange(new_zoom);
}

void Graph::sanityXRangeZoom()
{
	m_state.xRangeZoom.min = std::max(m_state.xRangeZoom.min, m_state.xRange.min);
	m_state.xRangeZoom.max = std::min(m_state.xRangeZoom.max, m_state.xRange.max);
}

void Graph::clearGraphCache()
{
	m_graphCache.clear();
}

void Graph::clearMiniMapCache()
{
	m_miniMapCache = QPixmap();
}

const Graph::Style& Graph::style() const
{
	return m_style;
}

void Graph::setStyle(const Graph::Style &st)
{
	m_style = st;
	emit styleChanged();
}

void Graph::setDefaultChannelStyle(const GraphChannel::Style &st)
{
	m_defaultChannelStyle = st;
}

GraphChannel::Style Graph::defaultChannelStyle() const
{
	return m_defaultChannelStyle;
}

QVariantMap Graph::mergeMaps(const QVariantMap &base, const QVariantMap &overlay) const
{
	QVariantMap ret = base;
	QMapIterator<QString, QVariant> it(overlay);
	while(it.hasNext()) {
		it.next();
		ret[it.key()] = it.value();
	}
	return ret;
}

void Graph::makeXAxis()
{
	if (m_model->xAxisType() == GraphModel::XAxisType::Value) {
		static constexpr int64_t Value = 1;
		static constexpr int64_t Kilo = 1000 * Value;
		static constexpr int64_t Mega = 1000 * Kilo;
		static constexpr int64_t Giga = 1000 * Mega;

		static const std::map<int64_t, XAxis> intervals {
			{1 * Value, {0, 1, XAxis::LabelScale::Value}},
			{2 * Value, {0, 2, XAxis::LabelScale::Value}},
			{5 * Value, {0, 5, XAxis::LabelScale::Value}},
			{10 * Value, {0, 5, XAxis::LabelScale::Value}},
			{20 * Value, {0, 5, XAxis::LabelScale::Value}},
			{50 * Value, {0, 5, XAxis::LabelScale::Value}},
			{100 * Value, {0, 5, XAxis::LabelScale::Value}},
			{200 * Value, {0, 5, XAxis::LabelScale::Value}},
			{500 * Value, {0, 5, XAxis::LabelScale::Value}},
			{1 * Kilo, {0, 1, XAxis::LabelScale::Kilo}},
			{2 * Kilo, {0, 2, XAxis::LabelScale::Kilo}},
			{5 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{10 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{20 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{50 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{100 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{200 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{500 * Kilo, {0, 5, XAxis::LabelScale::Kilo}},
			{1 * Mega, {0, 1, XAxis::LabelScale::Mega}},
			{2 * Mega, {0, 2, XAxis::LabelScale::Mega}},
			{5 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{10 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{20 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{50 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{100 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{200 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{500 * Mega, {0, 5, XAxis::LabelScale::Mega}},
			{1 * Giga, {0, 1, XAxis::LabelScale::Giga}},
			{2 * Giga, {0, 2, XAxis::LabelScale::Giga}},
			{5 * Giga, {0, 5, XAxis::LabelScale::Giga}},
			{10 * Giga, {0, 5, XAxis::LabelScale::Giga}},
			{20 * Giga, {0, 5, XAxis::LabelScale::Giga}},
			{50 * Giga, {0, 5, XAxis::LabelScale::Giga}},
			{100 * Giga, {0, 5, XAxis::LabelScale::Giga}},
			{200 * Giga, {0, 5, XAxis::LabelScale::Giga}},
			{500 * Giga, {0, 5, XAxis::LabelScale::Giga}},
		};
		int tick_units = 5;
		int tick_px = u2px(tick_units);
		timemsec_t t1 = posToTime(0);
		timemsec_t t2 = posToTime(tick_px);
		int64_t interval = t2 - t1;
		if(interval > 0) {
			auto lb = intervals.lower_bound(interval);
			if(lb == intervals.end())
				lb = --intervals.end();
			XAxis &axis = m_state.xAxis;
			axis = lb->second;
			axis.tickInterval = lb->first;
		}
		else {
			XAxis &axis = m_state.xAxis;
			axis.tickInterval = 0;
		}
	}
	else if (m_model->xAxisType() == GraphModel::XAxisType::Timeline) {
		shvLogFuncFrame();
		static constexpr int64_t MSec = 1;
		static constexpr int64_t Sec = 1000 * MSec;
		static constexpr int64_t Min = 60 * Sec;
		static constexpr int64_t Hour = 60 * Min;
		static constexpr int64_t Day = 24 * Hour;
		static constexpr int64_t Month = 30 * Day;
		static constexpr int64_t Year = 365 * Day;
		// tick interval -> number of subticks
		static const std::map<int64_t, int> intervals
			{
			 {1 * MSec, 1},
			 {2 * MSec, 2},
			 {5 * MSec, 5},
			 {10 * MSec, 5},
			 {20 * MSec, 5},
			 {50 * MSec, 5},
			 {100 * MSec, 5},
			 {200 * MSec, 5},
			 {500 * MSec, 5},
			 {1 * Sec, 1},
			 {2 * Sec, 2},
			 {5 * Sec, 5},
			 {10 * Sec, 5},
			 {20 * Sec, 5},
			 {30 * Sec, 3},
			 {1 * Min, 1},
			 {2 * Min, 2},
			 {5 * Min, 5},
			 {10 * Min, 5},
			 {20 * Min, 5},
			 {30 * Min, 3},
			 {1 * Hour, 1},
			 {2 * Hour, 2},
			 {3 * Hour, 3},
			 {6 * Hour, 6},
			 {12 * Hour, 6},
			 {1 * Day, 1},
			 {2 * Day, 2},
			 {5 * Day, 5},
			 {10 * Day, 5},
			 {20 * Day, 5},
			 {1 * Month, 1},
			 {3 * Month, 1},
			 {6 * Month, 1},
			 {1 * Year, 1},
			 {2 * Year, 1},
			 {5 * Year, 1},
			 {10 * Year, 1},
			 {20 * Year, 1},
			 {50 * Year, 1},
			 {100 * Year, 1},
			 {200 * Year, 1},
			 {500 * Year, 1},
			 {1000 * Year, 1},
			 };
		int tick_units = 5;
		// the widest label "HH:mm:ss.zzz" plus a gap must fit between two ticks
		const int label_px = QFontMetrics(m_style.font()).horizontalAdvance(QStringLiteral("00:00:00.000"));
		int tick_px = std::max(u2px(tick_units), label_px + u2px(2));
		// round up, posToTime() truncates to msec, which makes the ticks too dense when zoomed in
		const int axis_px = m_layout.xAxisRect.right() - m_layout.xAxisRect.left();
		const timemsec_t range_msec = xRangeZoom().interval();
		int64_t interval = 0;
		if (axis_px > 0 && range_msec > 0) {
			interval = static_cast<int64_t>(std::ceil(static_cast<double>(range_msec) * tick_px / axis_px));
		}
		if(interval > 0) {
			auto lb = intervals.lower_bound(interval);
			if (lb == intervals.end()) {
				lb = --intervals.end();
			}
			XAxis &axis = m_state.xAxis;
			axis.tickInterval = lb->first;
			axis.subtickEvery = lb->second;
			shvDebug() << "interval:" << axis.tickInterval;
		}
		else {
			XAxis &axis = m_state.xAxis;
			axis.tickInterval = 0;
		}
	}
	else {
		int tick_units = 10;
		int tick_px = u2px(tick_units);
		timemsec_t t1 = posToTime(0);
		timemsec_t t2 = posToTime(tick_px);
		int64_t interval = t2 - t1;

		if (interval <= 0) {
			interval = 1;
		}

		m_state.xAxis.tickInterval = interval;
		m_state.xAxis.subtickEvery = 0;

		if (interval > 2) {
			m_state.xAxis.subtickEvery = 2;
		}

		m_state.xAxis.labelScale = XAxis::LabelScale::Value;
	}
}

timemsec_t Graph::xAxisWallTime(timemsec_t t) const
{
	if (m_model->xAxisType() != GraphModel::XAxisType::Timeline) {
		return t;
	}
#if QT_CONFIG(timezone)
	const QDateTime dt = QDateTime::fromMSecsSinceEpoch(t, m_timeZone);
#else
	const QDateTime dt = QDateTime::fromMSecsSinceEpoch(t);
#endif
	return t + dt.offsetFromUtc() * 1000LL;
}

timemsec_t Graph::xAxisFirstTick(timemsec_t min, timemsec_t interval) const
{
	return xAxisNextTick(min - 1, interval);
}

timemsec_t Graph::xAxisNextTick(timemsec_t t, timemsec_t interval) const
{
	// The first tick after t, timeline ticks are aligned to the wall clock of the graph time zone.
	const timemsec_t next = t - floorMod(xAxisWallTime(t), interval) + interval;
	const timemsec_t rem = floorMod(xAxisWallTime(next), interval);
	if (rem == 0) {
		return next;
	}
	// UTC offset has changed (DST), the first aligned time after the change is just before or after next.
	const timemsec_t back = next - rem;
	if (back > t && floorMod(xAxisWallTime(back), interval) == 0) {
		return back;
	}
	return back + interval;
}

void Graph::makeYAxis(qsizetype channel_ix)
{
	shvLogFuncFrame();
	GraphChannel *ch = channelAt(channel_ix);

	if (!ch) {
		shvWarning() << "Invalid channel index" << channel_ix;
		return;
	}

	if(ch->yAxisRect().height() == 0)
		return;
	YRange range = ch->yRangeZoom();
	if(qFuzzyIsNull(range.interval()))
		return;
	int tick_units = 1;
	int tick_px = u2px(tick_units);
	double d1 = ch->posToValue(0);
	double d2 = ch->posToValue(tick_px);
	double tick_interval = d1 - d2;
	if(qFuzzyIsNull(tick_interval)) {
		shvError() << "channel:" << channel_ix << "Y axis interval == 0";
		return;
	}
	shvDebug() << "range min:" << range.min << "max:"<< range.max << "interval:" << range.interval() << "tick interval:" << tick_interval;
	double pow = 1;
	if( tick_interval >= 1 ) {
		while(tick_interval >= 7) {
			tick_interval /= 10;
			pow *= 10;
		}
	}
	else {
		while(tick_interval > 0 && tick_interval < 1) {
			tick_interval *= 10;
			pow /= 10;
		}
	}

	GraphChannel::YAxis &axis = ch->m_state.axis;
	// snap to closest 1, 2, 5
	if(tick_interval < 1.5) {
		axis.tickInterval = 1 * pow;
		axis.subtickEvery = tick_units;
	}
	else if(tick_interval < 3) {
		axis.tickInterval = 2 * pow;
		axis.subtickEvery = tick_units;
	}
	else if(tick_interval < 7) {
		axis.tickInterval = 5 * pow;
		axis.subtickEvery = tick_units;
	}
	else if(tick_interval < 10) {
		axis.tickInterval = 5 * pow * 10;
		axis.subtickEvery = tick_units;
	}
	else
		shvWarning() << "snapping interval error, interval:" << tick_interval;
	shvDebug() << channel_ix << "axis.tickInterval:" << axis.tickInterval << "subtickEvery:" << axis.subtickEvery;
}

void Graph::moveSouthFloatingBarBottom(int bottom)
{
	// unfortunatelly called from draw() method
	m_layout.miniMapRect.moveBottom(bottom);
	m_layout.xAxisRect.moveBottom(m_layout.miniMapRect.top());
	m_layout.cornerCellRect.moveBottom(m_layout.miniMapRect.bottom());
}

QString Graph::elidedText(const QString &text, const QFont &font, const QRect &rect)
{
	QString res;
	QFontMetrics fm(font);
	int text_width = fm.horizontalAdvance(text);

	if (text_width < rect.width()) {
		res = text;
	}
	else {
		int row_count = rect.height() / fm.height();
		res = fm.elidedText(text, Qt::TextElideMode::ElideLeft, row_count * rect.width() - fm.averageCharWidth());
	}

	return res;
}

std::optional<std::pair<Sample, int>> Graph::posToSample(const QPoint &pos) const
{
	auto ch_ix = posToChannel(pos);
	if (!ch_ix) {
		return {};
	}

	timemsec_t time = posToTime(pos.x());
	const GraphChannel *ch = channelAt(ch_ix.value());
	const GraphModel::ChannelInfo channel_info = model()->channelInfo(ch->modelIndex());
	shvDebug() << channel_info.shvPath << channel_info.typeDescr.toRpcValue().toCpon();
	auto channel_sample_type = channel_info.typeDescr.sampleType();
	Sample s;
	if (channel_sample_type == shv::core::utils::ShvTypeDescr::SampleType::Discrete) {
		s = timeToPreviousSample(ch_ix.value(), time);
	}
	else {
		s = timeToSample(ch_ix.value(), time);
	}

	return std::pair<Sample, int>{s, ch_ix.value()};
}

QVariantMap Graph::sampleValues(qsizetype channel_ix, const shv::visu::timeline::Sample &s) const
{
	QVariantMap ret;
	const GraphChannel *ch = channelAt(channel_ix);
	const GraphModel::ChannelInfo channel_info = model()->channelInfo(ch->modelIndex());
	shvDebug() << channel_info.shvPath << channel_info.typeDescr.toRpcValue().toCpon();

	QDateTime dt = QDateTime::fromMSecsSinceEpoch(s.time);
#if QT_CONFIG(timezone)
	dt = dt.toTimeZone(timeZone());
#endif
	ret[KEY_SAMPLE_TIME] = dt;
	ret[KEY_SAMPLE_VALUE] = s.value;
	if(shv::coreqt::Utils::isValueNotAvailable(s.value)) {
		ret[KEY_SAMPLE_PRETTY_VALUE] = tr("Not available");
		return ret;
	}
	auto rv = shv::coreqt::Utils::qVariantToRpcValue(s.value);
	if (channel_info.typeDescr.type() == shv::core::utils::ShvTypeDescr::Type::Decimal) {
		ret[KEY_SAMPLE_PRETTY_VALUE] = QLocale::system().toString(s.value.toDouble(), 'f', channel_info.typeDescr.decimalPlaces());
	}
	else {
		const auto &type_info = model()->typeInfo();
		if (type_info.isValid()) {
			shvDebug() << "1:" << rv.toCpon();
			rv = type_info.applyTypeDescription(rv, channel_info.typeDescr);
			shvDebug() << "2:" << rv.toCpon();
			ret[KEY_SAMPLE_PRETTY_VALUE] = shv::coreqt::Utils::rpcValueToQVariant(rv);
		}
		else {
			ret[KEY_SAMPLE_PRETTY_VALUE] = s.value;
		}
	}
	return ret;
}

const QRect& Graph::rect() const
{
	return  m_layout.rect;
}

const QRect& Graph::miniMapRect() const
{
	return  m_layout.miniMapRect;
}

const QRect& Graph::cornerCellRect() const
{
	return  m_layout.cornerCellRect;
}

QVariantMap Graph::toolTipValues(const QPoint &pos) const
{
	const auto sample_channel_ix = posToSample(pos);
	if (!sample_channel_ix) {
		return {};
	}

	return sampleValues(sample_channel_ix->second, sample_channel_ix->first);
}

QRect Graph::southFloatingBarRect() const
{
	QRect ret = m_layout.miniMapRect.united(m_layout.xAxisRect);
	ret.setX(0);
	return ret;
}

Graph::CrossHairPos::CrossHairPos() = default;

Graph::CrossHairPos::CrossHairPos(qsizetype ch_ix, const QPoint &pos)
	: channelIndex(ch_ix), position(pos)
{
}

bool Graph::CrossHairPos::isValid() const
{
	return channelIndex >= 0 && !position.isNull();
}

int Graph::u2px(double u) const
{
	return static_cast<int>(u2pxf(u));
}

double Graph::u2pxf(double u) const
{
	int sz = m_style.unitSize();
	return sz * u;
}

double Graph::px2u(int px) const
{
	double sz = m_style.unitSize();
	return (px / sz);
}

QString Graph::durationToString(timemsec_t duration)
{
	if (m_model->xAxisType() == GraphModel::XAxisType::Timeline) {
		static constexpr timemsec_t SEC = 1000;
		static constexpr timemsec_t MIN = 60 * SEC;
		static constexpr timemsec_t HOUR = 60 * MIN;
		static constexpr timemsec_t DAY = 24 * HOUR;
		auto sign = duration < 0? "-": "";
		if (duration < 0) {
			duration = -duration;
		}
		if(duration < MIN) {
			return sign + tr("%1.%2 sec").arg(duration / SEC).arg(duration % SEC, 3, 10, QChar('0'));
		}
		if(duration < HOUR) {
			const auto min = duration / MIN;
			const auto sec = (duration % MIN) / SEC;
			const auto msec = duration % SEC;
			auto ret = sign + tr("%1:%2.%3 min").arg(min).arg(sec, 2, 10, QChar('0')).arg(msec, 3, 10, QChar('0'));
			return ret;
		}
		if(duration < DAY) {
			const auto hour = duration / HOUR;
			const auto min = (duration % HOUR) / MIN;
			const auto sec = (duration % MIN) / SEC;
			return sign + tr("%1:%2:%3", "time").arg(hour).arg(min, 2, 10, QChar('0')).arg(sec, 2, 10, QChar('0'));
		}
		{
			const auto day = duration / DAY;
			const auto hour = (duration % DAY) / HOUR;
			const auto min = (duration % HOUR) / MIN;
			const auto sec = (duration % MIN) / SEC;
			return sign + tr("%1 day %2:%3:%4").arg(day).arg(hour).arg(min, 2, 10, QChar('0')).arg(sec, 2, 10, QChar('0'));
		}
	}

	return QString::number(duration);
}

namespace {
QString rstr(const QRect &r)
{
	return QStringLiteral("[%1, %2](%3, %4)").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}
}

void Graph::makeLayout(const QRect &pref_rect)
{
	shvLogFuncFrame() << rstr(pref_rect);
	clearMiniMapCache();
	clearGraphCache();

	QSize graph_size;
	graph_size.setWidth(pref_rect.width());
	int x_axis_height = u2px(m_style.xAxisHeight());
	if (m_model->xAxisType() == GraphModel::XAxisType::Timeline) {
		// tick + time row + date row
		const QFontMetrics fm(m_style.font());
		const QFontMetrics date_fm(timelineDateFont(m_style.font()));
		const int labels_height = 2 * u2px(m_state.xAxis.tickLen) + fm.height() + date_fm.height() + u2px(0.2);
		x_axis_height = std::max(x_axis_height, labels_height);
	}

	int grid_w = graph_size.width();
	int x_axis_pos = 0;
	x_axis_pos += u2px(m_style.leftMargin());
	x_axis_pos += u2px(m_style.verticalHeaderWidth());

	if (m_style.isYAxisVisible())
		x_axis_pos += u2px(m_style.yAxisWidth());

	grid_w -= x_axis_pos;
	grid_w -= u2px(m_style.rightMargin());
	m_layout.miniMapRect.setHeight(u2px(m_style.miniMapHeight()));
	m_layout.miniMapRect.setLeft(x_axis_pos);
	m_layout.miniMapRect.setWidth(grid_w);

	m_layout.xAxisRect = m_layout.miniMapRect;
	m_layout.xAxisRect.setHeight(x_axis_height);

	m_layout.cornerCellRect = m_layout.xAxisRect;
	m_layout.cornerCellRect.setHeight(m_layout.cornerCellRect.height() + m_layout.miniMapRect.height());
	m_layout.cornerCellRect.setLeft(u2px(m_style.leftMargin()));
	m_layout.cornerCellRect.setWidth(m_layout.xAxisRect.left() - m_layout.cornerCellRect.left());

	// clear stale geometry so hidden channels cannot interact with the mouse
	for (int i = 0; i < m_channels.count(); ++i) {
		GraphChannel *ch = channelAt(i);
		ch->m_layout.graphAreaRect = {};
		ch->m_layout.graphDataGridRect = {};
		ch->m_layout.verticalHeaderRect = {};
		ch->m_layout.yAxisRect = {};
	}
	QVector<int> visible_channels = visibleChannels();
	int sum_h_min = 0;
	struct Rest { int index; int rest; };
	QVector<Rest> rests;
	for (int i : visible_channels) {
		GraphChannel *ch = channelAt(i);
		ch->m_effectiveStyle = mergeMaps(m_defaultChannelStyle, ch->style());
		int ch_h = u2px(ch->m_effectiveStyle.heightMin());
		if(ch->isMaximized())
			rests << Rest{.index = i, .rest = pref_rect.height()};
		else
			rests << Rest{.index = i, .rest = u2px(ch->m_effectiveStyle.heightRange())};
		ch->m_layout.graphAreaRect.setLeft(x_axis_pos);
		ch->m_layout.graphAreaRect.setWidth(grid_w);
		ch->m_layout.graphAreaRect.setHeight(ch_h);
		sum_h_min += ch_h;
		if(i > 0)
			sum_h_min += u2px(m_style.channelSpacing());
	}
	sum_h_min += x_axis_height;
	sum_h_min += u2px(m_style.miniMapHeight());
	qsizetype h_rest = pref_rect.height();
	h_rest -= sum_h_min;
	h_rest -= u2px(m_style.topMargin());
	h_rest -= u2px(m_style.bottomMargin());
	if(h_rest > 0) {
		// distribute free widget height space to channel's rects heights
		std::sort(rests.begin(), rests.end(), [](const Rest &a, const Rest &b) {
			return a.rest < b.rest;
		});
		for (qsizetype i = 0; i < rests.count(); ++i) {
			auto fair_rest = h_rest / (rests.count() - i);
			const Rest &r = rests[i];
			GraphChannel *ch = channelAt(r.index);
			qsizetype h = r.rest;
			h = std::min(h, fair_rest);
			ch->m_layout.graphAreaRect.setHeight(static_cast<int>(ch->m_layout.graphAreaRect.height() + h));
			h_rest -= h;
		}
	}
	// shift channel rects
	int widget_height = 0;
	widget_height += u2px(m_style.topMargin());
	for (auto i = 0; i < visible_channels.count(); ++i) {
		GraphChannel *ch = channelAt(visible_channels[i]);

		ch->m_layout.graphAreaRect.moveTop(widget_height);

		ch->m_layout.verticalHeaderRect = ch->m_layout.graphAreaRect;
		ch->m_layout.verticalHeaderRect.setX(u2px(m_style.leftMargin()));
		ch->m_layout.verticalHeaderRect.setWidth(u2px(m_style.verticalHeaderWidth()));

		ch->m_layout.yAxisRect = ch->m_layout.verticalHeaderRect;
		ch->m_layout.yAxisRect.moveLeft(ch->m_layout.verticalHeaderRect.right());
		ch->m_layout.yAxisRect.setWidth((m_style.isYAxisVisible()) ? u2px(m_style.yAxisWidth()) : 0);

		widget_height += ch->m_layout.graphAreaRect.height();
		if (i + 1 < visible_channels.count()) {
			widget_height += u2px(m_style.channelSpacing());
		}
	}

	// make data area rect a bit slimmer to not clip wide graph line
	for (int i : visible_channels) {
		GraphChannel *ch = channelAt(i);
		int line_width = u2px(ch->m_effectiveStyle.lineWidth());
		ch->m_layout.graphDataGridRect = ch->m_layout.graphAreaRect.adjusted(0, line_width, 0, -line_width);
		shvDebug() << "channel:" << i << "graphDataGridRect:" << rstr(ch->m_layout.graphDataGridRect);
	}

	m_layout.xAxisRect.moveTop(widget_height);
	widget_height += x_axis_height;
	m_layout.miniMapRect.moveTop(widget_height);
	widget_height += u2px(m_style.miniMapHeight());
	widget_height += u2px(m_style.bottomMargin());

	graph_size.setHeight(widget_height);
	shvDebug() << "\tw:" << graph_size.width() << "h:" << graph_size.height();
	m_layout.rect = pref_rect;
	m_layout.rect.setSize(graph_size);
	shvDebug() << "m_layout.rect:" << rstr(m_layout.rect);

	makeXAxis();
	for (auto i = visible_channels.count() - 1; i >= 0; --i) {
		makeYAxis(visible_channels[i]);
	}
}

void Graph::drawRectText(QPainter *painter, const QRect &rect, const QString &text, const QFont &font, const QColor &color, const QColor &background, int inset)
{
	painter->save();
	if(background.isValid())
		painter->fillRect(rect, background);
	QPen pen;
	pen.setColor(color);
	painter->setPen(pen);
	painter->drawRect(rect);
	painter->setFont(font);
	painter->drawText(rect.adjusted(inset/2, 0, 0, 0), text);
	painter->restore();
}

void Graph::drawCenterTopText(QPainter *painter, const QPoint &top_center, const QString &text, const QFont &font, const QColor &color, const QColor &background)
{
	QFontMetrics fm(font);
	QRect br = fm.boundingRect(text);
	int inset = u2px(0.2)*2;
	br.adjust(-inset, 0, inset, 0);
	br.moveCenter(top_center);
	br.moveTop(top_center.y());
	drawRectText(painter, br, text, font, color, background, inset);
}

void Graph::drawLeftBottomText(QPainter *painter, const QPoint &left_bottom, const QString &text, const QFont &font, const QColor &color, const QColor &background)
{
	QFontMetrics fm(font);
	QRect br = fm.boundingRect(text);
	int inset = u2px(0.2)*2;
	br.adjust(-inset, 0, inset, 0);
	br.moveLeft(left_bottom.x());
	br.moveBottom(left_bottom.y());
	drawRectText(painter, br, text, font, color, background, inset);
}

void Graph::drawRightBottomText(QPainter *painter, const QPoint &right_bottom, const QString &text, const QFont &font, const QColor &color, const QColor &background)
{
	QFontMetrics fm(font);
	QRect br = fm.boundingRect(text);
	int inset = u2px(0.2)*2;
	br.adjust(-inset, 0, inset, 0);
	br.moveRight(right_bottom.x());
	br.moveBottom(right_bottom.y());
	drawRectText(painter, br, text, font, color, background, inset);
}

void Graph::drawCenterBottomText(QPainter *painter, const QPoint &top_center, const QString &text, const QFont &font, const QColor &color, const QColor &background)
{
	QFontMetrics fm(font);
	QRect br = fm.boundingRect(text);
	int inset = u2px(0.2)*2;
	br.adjust(-inset, 0, inset, 0);
	br.moveCenter(top_center);
	br.moveBottom(top_center.y());
	drawRectText(painter, br, text, font, color, background, inset);
}

void Graph::drawLeftCenterText(QPainter *painter, const QPoint &left_center, const QString &text, const QFont &font, const QColor &color, const QColor &background)
{
	QFontMetrics fm(font);
	QRect br = fm.boundingRect(text);
	int inset = u2px(0.2)*2;
	br.adjust(-inset, 0, inset, 0);
	br.moveCenter(left_center);
	br.moveLeft(left_center.x());
	drawRectText(painter, br, text, font, color, background, inset);
}

QVector<int> Graph::visibleChannels() const
{
	QVector<int> visible_channels;
	int maximized_channel = maximizedChannelIndex();

	if (maximized_channel >= 0) {
		visible_channels << maximized_channel;
	}
	else if (channelFilter()) {
		for (int i = 0; i < m_channels.count(); ++i) {
			QString shv_path = model()->channelInfo(m_channels[i]->modelIndex()).shvPath;
			if(m_channelFilter && m_channelFilter.value().isPathPermitted(shv_path)) {
				visible_channels << i;
			}
		}
	}
	else {
		for (int i = 0; i < m_channels.count(); ++i)
			visible_channels << i;
	}

	return visible_channels;
}

void Graph::setVisualSettingsAndChannelFilter(const VisualSettings &settings)
{
	QSet<QString> permitted_paths;

	for (int i = 0; i < settings.channels.count(); ++i) {
		const VisualSettings::Channel &channel_settings = settings.channels[i];
		for (int j = i; j < m_channels.count(); ++j) {
			GraphChannel *channel = m_channels[j];
			if (channel->shvPath() == channel_settings.shvPath) {
				permitted_paths.insert(channel_settings.shvPath);

				if (!channel_settings.style.isEmpty()) {
					channel->setStyle(channel_settings.style);
				}

				m_channels.insert(i, m_channels.takeAt(j));
				break;
			}
		}
	}

	setChannelFilter(ChannelFilter(permitted_paths, settings.name));
}

void Graph::resizeChannelHeight(qsizetype ix, int delta_px)
{
	GraphChannel *ch = channelAt(ix);

	if (ch != nullptr) {
		GraphChannel::Style ch_style = ch->style();

		double h = px2u(ch->verticalHeaderRect().height() + (delta_px));

		if (h > GraphChannel::Style::DEFAULT_HEIGHT_MIN) {
			ch_style.setHeightMax(h);
			ch_style.setHeightMin(h);
			ch->setStyle(ch_style);
			emit layoutChanged();
		}
	}
}

void Graph::resizeVerticalHeaderWidth(int delta_px)
{
	double w = m_style.verticalHeaderWidth() + px2u(delta_px);

	if (w < MIN_VERTICAL_HEADER_WIDTH) {
		w = MIN_VERTICAL_HEADER_WIDTH;
	}

	m_style.setVerticalHeaderWidth(w);
	emit layoutChanged();
}

Graph::VisualSettings Graph::visualSettings() const
{
	VisualSettings visual_settings;
	for (int ix : visibleChannels()) {
		const GraphChannel *channel = channelAt(ix);
		visual_settings.channels << VisualSettings::Channel{ .shvPath = channel->shvPath(), .style = channel->style() };
	}

	return visual_settings;
}

int Graph::maximizedChannelIndex() const
{
	for (int i = 0; i < m_channels.count(); ++i) {
		GraphChannel *ch = m_channels[i];
		if(ch->isMaximized()) {
			return i;
		}
	}

	return -1;
}
#ifdef WITH_SHV_SVG
void Graph::draw(QSvgGenerator *svg_generator, const QRect &rect)
{
	auto orig_layout = m_layout.rect;
	makeLayout(rect);
	QPainter painter(svg_generator);
	draw(&painter, rect, rect);
	makeLayout(orig_layout);
}
#endif
void Graph::draw(QPainter *painter, const QRect &dirty_rect, const QRect &view_rect)
{
	drawBackground(painter, dirty_rect);
	bool draw_cross_hair_time_marker = false;
	if (m_graphCache.isEmpty()) {
		for (int i : visibleChannels()) {
			const GraphChannel *ch = channelAt(i);
			QPixmap channel_pixmap(ch->m_layout.graphAreaRect.width(), ch->m_layout.graphAreaRect.height());
			QPainter p(&channel_pixmap);
			p.translate(-ch->m_layout.graphAreaRect.topLeft());
			Graph::drawBackground(&p, i);
			Graph::drawGrid(&p, i);
			Graph::drawSamples(&p, i);
			m_graphCache[i] = channel_pixmap;
		}
	}
	for (int i : visibleChannels()) {
		const GraphChannel *ch = channelAt(i);
		if(dirty_rect.intersects(ch->graphAreaRect())) {
			painter->drawPixmap(ch->m_layout.graphAreaRect.topLeft(), m_graphCache.value(i));
			drawBackground(painter, i);
			drawGrid(painter, i);
			drawSamples(painter, i);
			drawProbes(painter, i);
			//drawCrossHair(painter, i);
			draw_cross_hair_time_marker = true;
			drawCurrentTime(painter, i);
		}
		if(dirty_rect.intersects(ch->verticalHeaderRect()))
			drawVerticalHeader(painter, i);
		if(dirty_rect.intersects(ch->yAxisRect()))
			drawYAxis(painter, i);
	}

	//Info bubble must be rendered only after all channels have been rendered
	for (int i : visibleChannels()) {
		const GraphChannel *ch = channelAt(i);
		if(dirty_rect.intersects(ch->graphAreaRect())) {
			drawCrossHair(painter, i);
		}
	}

	if(draw_cross_hair_time_marker)
		drawCrossHairTimeMarker(painter);
	int minimap_bottom = view_rect.height() + view_rect.y();
	moveSouthFloatingBarBottom(minimap_bottom);
	if(dirty_rect.intersects(m_layout.cornerCellRect))
		drawCornerCell(painter);
	if(dirty_rect.intersects(miniMapRect()))
		drawMiniMap(painter);
	if(dirty_rect.intersects(m_layout.xAxisRect))
		drawXAxis(painter);
	if(dirty_rect.intersects(m_state.selectionRect))
		drawSelection(painter);
}

void Graph::drawBackground(QPainter *painter, const QRect &dirty_rect)
{
	painter->fillRect(dirty_rect, m_style.colorBackground());
}

void Graph::drawCornerCell(QPainter *painter)
{
	painter->fillRect(m_layout.cornerCellRect, m_style.colorPanel());

	QPen pen;
	pen.setWidth(u2px(0.1));
	pen.setColor(m_style.colorBackground());
	painter->setPen(pen);
	painter->drawRect(m_layout.cornerCellRect);
}

void Graph::drawMiniMap(QPainter *painter)
{
	if(m_layout.miniMapRect.width() <= 0)
		return;
	if(m_miniMapCache.isNull()) {
		shvDebug() << "creating minimap cache";
		m_miniMapCache = QPixmap(m_layout.miniMapRect.width(), m_layout.miniMapRect.height());
		QRect mm_rect(QPoint(), m_layout.miniMapRect.size());
		//int inset = mm_rect.height() / 10;
		//mm_rect.adjust(0, inset, 0, -inset);
		QPainter p(&m_miniMapCache);
		QPainter *painter2 = &p;
		painter2->fillRect(mm_rect, m_defaultChannelStyle.colorBackground());
		QVector<int> visible_channels = visibleChannels();
		for (int i : visible_channels) {
			GraphChannel *ch = channelAt(i);
			GraphChannel::Style ch_st = ch->m_effectiveStyle;
			ch_st.setLineAreaStyle(GraphChannel::Style::LineAreaStyle::Blank);
			ch_st.setHideDiscreteValuesInfo(true);
			DataRect drect{xRange(), ch->yRange()};
			drawSamplesMinimap(painter2, i, drect, mm_rect, ch_st);
		}
	}
	painter->drawPixmap(m_layout.miniMapRect.topLeft(), m_miniMapCache);
	int x1 = miniMapTimeToPos(xRangeZoom().min);
	int x2 = miniMapTimeToPos(xRangeZoom().max);
	painter->save();
	QPen pen;
	pen.setWidth(u2px(0.2));
	QPoint p1{x1, m_layout.miniMapRect.top()};
	QPoint p2{x1, m_layout.miniMapRect.bottom()};
	QPoint p3{x2, m_layout.miniMapRect.bottom()};
	QPoint p4{x2, m_layout.miniMapRect.top()};
	QColor bc(Qt::darkGray);
	bc.setAlphaF(0.8F);
	painter->fillRect(QRect{m_layout.miniMapRect.topLeft(), p2}, bc);
	painter->fillRect(QRect{p4, m_layout.miniMapRect.bottomRight()}, bc);
	pen.setColor(Qt::gray);
	painter->setPen(pen);
	painter->drawLine(m_layout.miniMapRect.topLeft(), p1);
	pen.setColor(Qt::white);
	painter->setPen(pen);
	painter->drawLine(p1, p2);
	painter->drawLine(p2, p3);
	painter->drawLine(p3, p4);
	pen.setColor(Qt::gray);
	painter->setPen(pen);
	painter->drawLine(p4, m_layout.miniMapRect.topRight());
	painter->restore();
}

const GraphModel::ChannelInfo& Graph::channelInfo(qsizetype channel) const
{
	const GraphChannel *ch = channelAt(channel);
	return model()->channelInfo(ch->modelIndex());
}

void Graph::drawVerticalHeader(QPainter *painter, int channel)
{
	int header_inset = u2px(m_style.headerInset());
	GraphChannel *ch = channelAt(channel);
	QColor c = m_style.colorForeground();
	QColor bc = m_style.colorPanel();
	QPen pen;
	pen.setColor(c);
	painter->setPen(pen);

	GraphModel::ChannelInfo chi = channelInfo(channel);

	painter->save();
	painter->fillRect(ch->m_layout.verticalHeaderRect, bc);

	painter->setClipRect(ch->m_layout.verticalHeaderRect);
	{
		QRect r = ch->m_layout.verticalHeaderRect;
		r.setWidth(header_inset);
		painter->fillRect(r, ch->m_effectiveStyle.color());
	}

	QFont font = m_style.font();
	font.setBold(true);
	painter->setFont(font);

	QRect text_rect = ch->m_layout.verticalHeaderRect.adjusted(2 * header_inset, header_inset, -header_inset, -header_inset);

	if (chi.name.isEmpty() || !m_style.isLocalizeShvPath()) {
		painter->drawText(text_rect, chi.shvPath);
	}
	else {
		int row_height = QFontMetrics(font).height();
		int row_count = text_rect.height() / row_height;

		QRect name_rect(text_rect.left(), text_rect.top(), text_rect.width(), (row_count - 1) * row_height);
		QString text = elidedText(chi.name, font, name_rect);
		painter->drawText(name_rect, text);

		if (font.pointSize() != -1) {
			font.setPointSizeF(m_style.font().pointSizeF() * 0.7);
		}
		else {
			font.setPixelSize(static_cast<int>(m_style.font().pixelSize() * 0.7));
		}
		painter->setFont(font);
		pen.setColor(c.darker(140));
		painter->setPen(pen);

		QTextOption path_row_text_option(Qt::AlignmentFlag::AlignBottom);
		path_row_text_option.setWrapMode(QTextOption::NoWrap);
		QRect path_rect(text_rect.left(), text_rect.bottom() - row_height, text_rect.width(), row_height);

		text = elidedText((m_style.isLocalizeShvPath())? chi.localizedShvPath.join("/"): chi.shvPath, font, path_rect);
		painter->drawText(path_rect, text, path_row_text_option);
	}

	painter->restore();
}

void Graph::drawBackground(QPainter *painter, int channel)
{
	if (m_graphCache.contains(channel)) {
		return;
	}
	const GraphChannel *ch = channelAt(channel);
	painter->fillRect(ch->m_layout.graphAreaRect, ch->m_effectiveStyle.colorBackground());
}

void Graph::drawGrid(QPainter *painter, int channel)
{
	if (m_graphCache.contains(channel)) {
		return;
	}

	const XAxis &x_axis = m_state.xAxis;
	if(!x_axis.isValid()) {
		// drawRectText(painter, ch->m_layout.graphAreaRect, "grid", m_style.font(), ch->m_effectiveStyle.colorGrid());
		return;
	}
	const auto *ch = channelAt(channel);
	const auto &y_axis = ch->m_state.axis;

	auto style = ch->effectiveStyle();
	QColor grid_color = style.colorGrid();
	painter->save();
	QPen pen_solid;
	pen_solid.setWidth(1);
	pen_solid.setColor(grid_color);
	painter->setPen(pen_solid);
	painter->drawRect(ch->m_layout.graphAreaRect);
	QPen pen_dot = pen_solid;
	pen_dot.setStyle(Qt::DotLine);
	painter->setPen(pen_dot);
	if (!style.isHideGrid()) {
		if (!style.isHideGridHorizontal() && x_axis.tickInterval > 0) {
			// draw X-axis grid
			const XRange range = xRangeZoom();
			for (timemsec_t t = xAxisFirstTick(range.min, x_axis.tickInterval); t <= range.max; t = xAxisNextTick(t, x_axis.tickInterval)) {
				int x = timeToPos(t);
				QPoint p1{x, ch->graphDataGridRect().top()};
				QPoint p2{x, ch->graphDataGridRect().bottom()};
				painter->drawLine(p1, p2);
			}
		}
		if (!style.isHideGridVertical() && y_axis.tickInterval > 0) {
			// draw Y-axis grid
			const YRange range = ch->yRangeZoom();
			double d1 = std::ceil(range.min / y_axis.tickInterval);
			d1 *= y_axis.tickInterval;
			if(d1 < range.min)
				d1 += y_axis.tickInterval;
			for (double d = d1; d <= range.max; d += y_axis.tickInterval) {
				int y = ch->valueToPos(d);
				QPoint p1{ch->graphDataGridRect().left(), y};
				QPoint p2{ch->graphDataGridRect().right(), y};
				if(qFuzzyIsNull(d)) {
					painter->setPen(pen_solid);
					painter->drawLine(p1, p2);
					painter->setPen(pen_dot);
				}
				else {
					painter->drawLine(p1, p2);
				}
			}
		}
	}
	painter->restore();
}

void Graph::drawXAxis(QPainter *painter)
{
	painter->fillRect(m_layout.xAxisRect, m_style.colorPanel());
	const XAxis &axis = m_state.xAxis;
	if(!axis.isValid()) {
		return;
	}

#if QT_CONFIG(timezone)
	auto date_time_tz = [this](timemsec_t epoch_msec) {
#else
	auto date_time_tz = [](timemsec_t epoch_msec) {
#endif
		QDateTime dt = QDateTime::fromMSecsSinceEpoch(epoch_msec);
#if QT_CONFIG(timezone)
		dt = dt.toTimeZone(m_timeZone);
#endif
		return dt;
	};

	painter->save();

	QFont font = m_style.font();
	QFontMetrics fm(font);
	QPen pen;
	pen.setWidth(u2px(0.1));
	int tick_len = u2px(axis.tickLen);

	pen.setColor(m_style.colorAxis());
	painter->setPen(pen);

	painter->setClipRect(m_layout.xAxisRect);
	painter->drawLine(m_layout.xAxisRect.topLeft(), m_layout.xAxisRect.topRight());

	const XRange range = xRangeZoom();
	if((axis.subtickEvery > 1) && (axis.tickInterval / axis.subtickEvery > 0)) {
		timemsec_t subtick_interval = axis.tickInterval / axis.subtickEvery;
		for (timemsec_t t = xAxisFirstTick(range.min, subtick_interval); t <= range.max; t = xAxisNextTick(t, subtick_interval)) {
			int x = timeToPos(t);
			QPoint p1{x, m_layout.xAxisRect.top()};
			QPoint p2{p1.x(), p1.y() + tick_len};
			painter->drawLine(p1, p2);
		}
	}
	const timemsec_t t1 = xAxisFirstTick(range.min, axis.tickInterval);
	if (m_model->xAxisType() == GraphModel::XAxisType::Timeline) {
		const QFont date_font = timelineDateFont(font);
		const QFontMetrics date_fm(date_font);
		QPen date_pen = pen;
		QColor date_color = date_pen.color();
		date_color.setAlphaF(date_color.alphaF() * static_cast<decltype(date_color.alphaF())>(0.65));
		date_pen.setColor(date_color);
		const QLocale locale;
		QString date_format = locale.dateFormat(QLocale::ShortFormat);
		const auto year_pos = date_format.indexOf(QChar('y'));
		if (year_pos >= 0) {
			auto year_end = year_pos;
			while (year_end < date_format.size() && date_format.at(year_end) == QChar('y')) {
				++year_end;
			}
			date_format.replace(year_pos, year_end - year_pos, QStringLiteral("yyyy"));
		}
		const QString time_format = axis.tickInterval < 1000 ? QStringLiteral("HH:mm:ss.zzz") : QStringLiteral("HH:mm:ss");
		const auto &axis_rect = m_layout.xAxisRect;
		const int text_top = axis_rect.top() + 2 * tick_len;
		std::optional<int> last_label_right;
		auto draw_labels = [&](timemsec_t t, int x, bool move_inside) {
			const QDateTime dt = date_time_tz(t);
			const QString time_text = dt.toString(time_format);
			const QString date_text = locale.toString(dt.date(), date_format);
			const int time_offset = -fm.horizontalAdvance(time_text) / 2;
			const int date_offset = -date_fm.horizontalAdvance(date_text) / 2;
			const QRect time_bounds = fm.tightBoundingRect(time_text).translated(time_offset, 0);
			const QRect date_bounds = date_fm.tightBoundingRect(date_text).translated(date_offset, 0);
			const QRect label_bounds = time_bounds.united(date_bounds);
			const int min_x = axis_rect.left() - label_bounds.left();
			const int max_x = axis_rect.right() - label_bounds.right();
			if (x < min_x || x > max_x) {
				if (!move_inside) {
					return;
				}
				x = std::max(min_x, std::min(x, max_x));
			}
			if (last_label_right && x + label_bounds.left() <= *last_label_right) {
				return;
			}
			painter->setFont(font);
			painter->drawText(QPoint{x + time_offset, text_top + fm.ascent()}, time_text);
			painter->setFont(date_font);
			painter->setPen(date_pen);
			painter->drawText(QPoint{x + date_offset, text_top + fm.height() + date_fm.ascent()}, date_text);
			painter->setPen(pen);
			last_label_right = x + label_bounds.right();
		};
		for (timemsec_t t = t1; t <= range.max; t = xAxisNextTick(t, axis.tickInterval)) {
			const int x = timeToPos(t);
			painter->drawLine(QPoint{x, axis_rect.top()}, QPoint{x, text_top});
			draw_labels(t, x, false);
		}
		if (!last_label_right) {
			// no label fits, move the first tick label inside or show at least the axis start
			const timemsec_t t = t1 <= range.max ? t1 : range.min;
			draw_labels(t, timeToPos(t), true);
		}
	}
	else {
		for (timemsec_t t = t1; t <= range.max; t = xAxisNextTick(t, axis.tickInterval)) {
			int x = timeToPos(t);
			QPoint p1{x, m_layout.xAxisRect.top()};
			QPoint p2{p1.x(), p1.y() + 2*tick_len};
			painter->drawLine(p1, p2);
			QString text;
			switch (axis.labelScale) {
			case XAxis::LabelScale::Value: {
				text = QStringLiteral("%1").arg(t);
				break;
			}
			case XAxis::LabelScale::Kilo: {
				text = QStringLiteral("%1").arg(t / 1000);
				break;
			}
			case XAxis::LabelScale::Mega: {
				text = QStringLiteral("%1").arg(t / 1000000);
				break;
			}
			case XAxis::LabelScale::Giga: {
				text = QStringLiteral("%1").arg(t / 1000000000);
				break;
			}
			}
			QRect r = fm.boundingRect(text);
			int inset = u2px(0.2);
			r.adjust(-inset, -inset, inset, inset);
			r.moveTopLeft(p2 + QPoint{-r.width() / 2, 0});
			painter->drawText(r, text);
		}

		QString text;
		switch (axis.labelScale) {
		case XAxis::LabelScale::Value: {
			text = m_model->xAxisUnits();
			break;
		}
		case XAxis::LabelScale::Kilo:
			text = "k" + m_model->xAxisUnits();
			break;
		case XAxis::LabelScale::Mega:
			text = "M" + m_model->xAxisUnits();
			break;
		case XAxis::LabelScale::Giga:
			text = "G" + m_model->xAxisUnits();
			break;
		}

		if (!text.isEmpty()) {
			text = '[' + text + ']';
			QRect r = fm.boundingRect(text);
			int inset = u2px(0.2);
			r.adjust(-inset, 0, inset, 0);
			r.moveTopLeft(m_layout.xAxisRect.topRight() + QPoint{-r.width() - u2px(0.2), 2*tick_len});
			painter->fillRect(r, m_style.colorPanel());
			painter->drawText(r, text);
		}
	}
	const auto current_time = m_state.currentTime;
	if(current_time.has_value()) {
		int x = timeToPos(current_time.value());
		if(x > m_layout.xAxisRect.left() + 10) {
			// draw marker + time string only if current time is slightly greater than graph leftmost time
			drawCurrentTimeMarker(painter, current_time.value());
		}
	}
	painter->restore();
}

void Graph::drawYAxis(QPainter *painter, int channel)
{
	if(!isYAxisVisible())
		return;

	const GraphChannel *ch = channelAt(channel);
	const GraphChannel::YAxis &axis = ch->m_state.axis;
	if(qFuzzyCompare(axis.tickInterval, 0)) {
		drawRectText(painter, ch->m_layout.yAxisRect, "y-axis", m_style.font(), ch->m_effectiveStyle.colorAxis());
		return;
	}
	painter->save();
	painter->fillRect(ch->m_layout.yAxisRect, m_style.colorPanel());
	QFont font = m_style.font();
	QFontMetrics fm(font);
	QPen pen;
	pen.setWidth(u2px(0.1));
	pen.setColor(ch->m_effectiveStyle.colorAxis());
	int tick_len = u2px(0.15);
	painter->setPen(pen);
	painter->drawLine(ch->m_layout.yAxisRect.bottomRight(), ch->m_layout.yAxisRect.topRight());

	const YRange range = ch->yRangeZoom();
	if(axis.subtickEvery > 1) {
		double subtick_interval = axis.tickInterval / axis.subtickEvery;
		double d0 = std::ceil(range.min / subtick_interval);
		d0 *= subtick_interval;
		if(d0 < range.min)
			d0 += subtick_interval;
		for (double d = d0; d <= range.max; d += subtick_interval) {
			int y = ch->valueToPos(d);
			QPoint p1{ch->m_layout.yAxisRect.right(), y};
			QPoint p2{p1.x() - tick_len, p1.y()};
			painter->drawLine(p1, p2);
		}
	}
	double d1 = std::ceil(range.min / axis.tickInterval);
	d1 *= axis.tickInterval;
	if(d1 < range.min)
		d1 += axis.tickInterval;
	for (double d = d1; d <= range.max; d += axis.tickInterval) {
		int y = ch->valueToPos(d);
		QPoint p1{ch->m_layout.yAxisRect.right(), y};
		QPoint p2{p1.x() - 2*tick_len, p1.y()};
		painter->drawLine(p1, p2);
		QString s = QString::number(d);
		QPoint label_pos;
		label_pos.setX(p2.x() - u2px(0.2) - fm.boundingRect(s).width());
		int digit_height = fm.ascent();
		if (d == d1) {
			label_pos.setY(p1.y());
		}
		else if (d == range.max) {
			label_pos.setY(p1.y() + digit_height);
		}
		else {
			label_pos.setY(p1.y() + digit_height/2);
		}
		painter->drawText(label_pos, s);
	}
	painter->restore();
}

std::function<QPoint (const Sample &s, Graph::TypeId meta_type_id)> Graph::dataToPointFn(const DataRect &src, const QRect &dest, const XRange &x_range)
{
	int le = dest.left();
	int ri = dest.right();
	int to = dest.top();
	int bo = dest.bottom();

	timemsec_t t1 = src.xRange.min;
	timemsec_t t2 = src.xRange.max;
	double d1 = src.yRange.min;
	double d2 = src.yRange.max;

	if (t2 - t1 == 0) {
		return nullptr;
	}

	if (!x_range.isValid() || x_range.isEmpty()) {
		return nullptr;
	}

	const timemsec_t all_time_size = x_range.interval();
	const timemsec_t zoom_time_size = src.xRange.interval();
	if (all_time_size <= 0 || zoom_time_size <= 0) {
		return nullptr;
	}

	const auto zoom_pixel_size = static_cast<int64_t>(ri - le);
	const auto all_pixel_size = zoom_pixel_size * all_time_size / zoom_time_size;
	if (all_pixel_size <= 0) {
		return nullptr;
	}

	auto time_to_pixel = [all_pixel_size, all_time_size, t1 = x_range.min](timemsec_t t) {
		return static_cast<int64_t>(static_cast<double>(t - t1) * static_cast<double>(all_pixel_size) / static_cast<double>(all_time_size));
	};

	const auto px1_norm = time_to_pixel(t1);

	if(std::abs(d2 - d1) < 1e-6)
		return nullptr;
	double ky = (to - bo) / (d2 - d1);

	return  [le, bo, time_to_pixel, px1_norm, d1, ky](const Sample &s, TypeId meta_type_id) -> QPoint {
		const timemsec_t t = s.time;
		const auto pixel = time_to_pixel(t) - px1_norm;
		double x = static_cast<double>(le) + static_cast<double>(pixel);
		// too big or too small pixel sizes can make painting problems
		static constexpr int MIN_INT2 = std::numeric_limits<int>::min() / 2;
		static constexpr int MAX_INT2 = std::numeric_limits<int>::max() / 2;
		int int_x = (x > MAX_INT2)? MAX_INT2 : (x < MIN_INT2)? MIN_INT2 : static_cast<int>(x);
		int int_y;
		if(shv::coreqt::Utils::isValueNotAvailable(s.value)) {
			int_y = VALUE_NOT_AVAILABLE_Y;
		}
		else {
			bool ok;
			double d = GraphModel::valueToDouble(s.value, meta_type_id, &ok);
			if(!ok) {
				shvWarning() << "Don't know how to convert qt type:" << s.value.typeName() << "to shv type:" << shv::core::utils::ShvTypeDescr::typeToString(meta_type_id);
				return QPoint();
			}
			double y = bo + (d - d1) * ky;
			int_y = (y > MAX_INT2)? MAX_INT2 : (y < MIN_INT2)? MIN_INT2 : static_cast<int>(y);
		}

		return QPoint{int_x, int_y};
	};
}

std::function<Sample (const QPoint &)> Graph::pointToDataFn(const QRect &src, const DataRect &dest)
{
	int le = src.left();
	int ri = src.right();
	int to = src.top();
	int bo = src.bottom();

	if(ri - le == 0)
		return nullptr;

	timemsec_t t1 = dest.xRange.min;
	timemsec_t t2 = dest.xRange.max;
	double d1 = dest.yRange.min;
	double d2 = dest.yRange.max;

	double kx = static_cast<double>(t2 - t1) / (ri - le);
	if(to - bo == 0)
		return nullptr;
	double ky = (d2 - d1) / (to - bo);

	return  [t1, le, kx, d1, bo, ky](const QPoint &p) -> Sample {
		const int x = p.x();
		const int y = p.y();
		auto t = static_cast<timemsec_t>(static_cast<double>(t1) + (x - le) * kx);
		double d = d1 + (y - bo) * ky;
		return Sample{t, d};
	};
}

std::function<timemsec_t (int)> Graph::posToTimeFn(const QPoint &src, const XRange &dest)
{
	int le = src.x();
	int ri = src.y();
	if(ri - le == 0)
		return nullptr;
	timemsec_t t1 = dest.min;
	timemsec_t t2 = dest.max;
	return [t1, t2, le, ri](int x) {
		return static_cast<timemsec_t>(static_cast<double>(t1) + static_cast<double>(x - le) * static_cast<double>(t2 - t1) / (ri - le));
	};
}

std::function<int (timemsec_t)> Graph::timeToPosFn(const XRange &src, const timeline::Graph::WidgetRange &dest)
{
	timemsec_t t1 = src.min;
	timemsec_t t2 = src.max;
	if(t2 - t1 <= 0)
		return nullptr;
	int le = dest.min;
	int ri = dest.max;
	return [t1, t2, le, ri](timemsec_t t) {
		return static_cast<timemsec_t>(le + static_cast<double>(t - t1) * (ri - le) / static_cast<double>(t2 - t1));
	};
}

std::function<int (double)> Graph::valueToPosFn(const YRange &src, const Graph::WidgetRange &dest)
{
	double d1 = src.min;
	double d2 = src.max;
	if(std::abs(d2 - d1) < 1e-6)
		return nullptr;

	int y1 = dest.min;
	int y2 = dest.max;
	return [d1, d2, y1, y2](double val) {
		return static_cast<int>(y1 + (val - d1) * (y2 - y1) / (d2 - d1));
	};
}

std::function<double (int)> Graph::posToValueFn(const Graph::WidgetRange &src, const YRange &dest)
{
	int bo = src.min;
	int to = src.max;
	if(bo == to)
		return nullptr;

	double d1 = dest.min;
	double d2 = dest.max;
	return [d1, d2, to, bo](int y) {
		return d1 + (y - bo) * (d2 - d1) / (to - bo);
	};
}

void Graph::emitPresentationDirty(const QRect &rect)
{
	emit presentationDirty(rect);
}

void Graph::emitChannelContextMenuRequest(int channel_index, const QPoint &mouse_pos)
{
	emit channelContextMenuRequest(channel_index, mouse_pos);
}

QString Graph::rectToString(const QRect &r)
{
	QString s = "%1,%2 %3x%4";
	return s.arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}

void Graph::drawDiscreteValueInfo(QPainter *painter, const QLine &arrow_line, const QVariant &pretty_value, bool shadowed_sample, bool is_repeated)
{
	QString info_text;
	if (auto map = pretty_value.toMap(); !map.isEmpty()) {
		QStringList lines;
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
		for (const auto &[key, val] : map.asKeyValueRange()) {
#else
		for (const auto& key : map.keys()) {
			const auto& val = map.value(key);
#endif
			lines << key + ": " + val.toString();
		}
		info_text = lines.join('\n');
	}
	else {
		info_text = pretty_value.toString();
	}
	if(info_text.isEmpty()) {
		info_text = tr("empty message\n(data error)");
	}
	QFontMetrics fm(m_style.font());
	QRect text_rect = fm.boundingRect(QRect(), Qt::AlignLeft, info_text);
	auto line_len = arrow_line.y2() - arrow_line.y1();
	Q_ASSERT(line_len > 0);
	text_rect.moveCenter(arrow_line.center());
	if (text_rect.height() < line_len / 2) {
		text_rect.moveBottom(arrow_line.center().y());
	}
	else if (text_rect.height() < line_len) {
		text_rect.moveTop(arrow_line.y1());
	}
	else {
		text_rect.moveBottom(arrow_line.y2());
	}
	int offset = 5;
	auto info_rect = text_rect.adjusted(-offset, 0, offset, 0);
	{
		auto pen = painter->pen();
		auto channel_color = pen.color();
		painter->save();
		pen.setColor(Qt::black);
		painter->setPen(pen);
		QColor bgc(effectiveStyle().colorForeground());
		painter->fillRect(info_rect, bgc);
		painter->drawText(text_rect, info_text);
		pen.setColor(channel_color.darker(150));
		painter->setPen(pen);
		painter->drawRect(info_rect);
	}
	if (shadowed_sample) {
		auto sz = text_rect.height() / 4;
		QRect rect(0, 0, sz, sz);
		rect.moveTopLeft(text_rect.topLeft());
		rect.moveTop(rect.top() + offset);
		{
			painter->save();
			painter->setPen(Qt::NoPen);
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
			painter->setBrush(QColor::fromString("goldenrod"));
#else
			painter->setBrush(QColor("goldenrod"));
#endif
			painter->drawEllipse(rect);
			painter->restore();
		}
		QRect r2(0, 0, 2 * rect.width() / 5, rect.height() / 3);
		r2.moveCenter(rect.center());
		r2.translate(-r2.width() / 4, -r2.height() / 3);
		QRect r3 = r2;
		r3.moveCenter(r2.bottomRight());
		auto pen = painter->pen();
		pen.setColor(Qt::black);
		painter->setPen(pen);
		painter->drawRect(r2);
		painter->drawRect(r3);
	}

	if (is_repeated) {
		auto sz = text_rect.height() / 4;
		QRect rect(0, 0, sz, sz);
		rect.moveTopRight(text_rect.topRight());
		rect.moveTop(rect.top() + offset);

		painter->setPen(Qt::NoPen);
		painter->setBrush(Qt::magenta);
		painter->drawEllipse(rect);

		painter->setPen(Qt::white);
		painter->drawText(rect, Qt::AlignCenter, "R");
	}

	painter->restore();
}

void Graph::drawSamples(QPainter *painter, int channel_ix, const DataRect &src_rect, const QRect &dest_rect, const GraphChannel::Style &channel_style, bool check_cache)
{
	if (check_cache && m_graphCache.contains(channel_ix)) {
		return;
	}
	const GraphChannel *ch = channelAt(channel_ix);
	shvLogFuncFrame() << "channel:" << channel_ix << ch->shvPath();
	auto model_ix = ch->modelIndex();
	QRect effective_dest_rect = dest_rect.isEmpty()? ch->graphDataGridRect(): dest_rect;
	GraphChannel::Style ch_style = channel_style.isEmpty()? ch->m_effectiveStyle: channel_style;
	const auto &channel_info = model()->channelInfo(ch->modelIndex());
	Graph::TypeId channel_meta_type_id = channel_info.typeDescr.type();
	const auto &samples = model()->samples(model_ix);
	if (!samples.count()) {
		return;
	}

	XRange xrange;
	YRange yrange;
	if(src_rect.isValid()) {
		xrange = src_rect.xRange;
		yrange = src_rect.yRange;
	}
	else {
		xrange = xRangeZoom();
		yrange = ch->yRangeZoom();
	}
	shvDebug() << "x-range min:" << xrange.min << "max:" << xrange.max << "interval:" << xrange.interval();
	auto sample2point = dataToPointFn(DataRect{xrange, yrange}, effective_dest_rect, xRange());

	if(!sample2point) {
		shvDebug() << "cannot construct sample2point() function";
		return;
	}

	painter->save();

	QPen line_pen;
	QColor line_color = ch_style.color();
	line_pen.setColor(line_color);
	{
		double d = ch_style.lineWidth();
		line_pen.setWidthF(u2pxf(d));
	}
	line_pen.setCapStyle(Qt::FlatCap);
	QRect clip_rect = effective_dest_rect.adjusted(0, -line_pen.width(), 0, line_pen.width());
	painter->setClipRect(clip_rect);
	painter->setPen(line_pen);

	if(m_model->xAxisType() == GraphModel::XAxisType::Histogram) {
		int bar_width = sample2point(Sample{1, 0}, channel_meta_type_id).x() - sample2point(Sample{0, 0}, channel_meta_type_id).x();

		auto ix1_opt = samples.greaterOrEqualTimeIndex(xrange.min);
		auto ix1 = ix1_opt.value_or(0);

		auto ix2_opt = samples.lessOrEqualTimeIndex(xrange.max);
		auto ix2 = ix2_opt.value_or(samples.count() - 1);

		int x_axis_y = sample2point(Sample{xrange.min, 0}, channel_meta_type_id).y();
		std::optional<int> last_x;

		painter->setPen(line_pen);
		QBrush brush(ch_style.lineAreaFillColor());
		for (auto i = ix1; i <= ix2; ++i) {
			const Sample &sample = samples.at(i);
			auto current_point = sample2point(sample, channel_meta_type_id);
			if (last_x && last_x.value() == current_point.x()) {
				continue;
			}

			QPoint p(current_point.x() - bar_width / 2, current_point.y());
			QRect bar_rect = QRect(p, QPoint(p.x() + bar_width, x_axis_y));
			painter->fillRect(bar_rect, brush);
			painter->drawRect(bar_rect);
		}
	}
	else if (channel_info.typeDescr.sampleType() == shv::core::utils::ShvTypeDescr::SampleType::Discrete) {
		auto ix1_opt = samples.greaterOrEqualTimeIndex(xrange.min);
		auto ix1 = ix1_opt.value_or(0);

		auto ix2_opt = samples.lessOrEqualTimeIndex(xrange.max);
		auto ix2 = ix2_opt.value_or(samples.count() - 1);

		std::optional<int> last_x;
		for (auto i = ix1; i <= ix2; ++i) {
			Sample sample = samples.at(i);
			auto current_point = sample2point(sample, channel_meta_type_id);
			if (last_x && last_x.value() == current_point.x()) {
				continue;
			}

			if (sample.isRepeated) {
				QPen p = line_pen;
				p.setStyle(Qt::PenStyle::DashLine);
				painter->setPen(p);
			}
			else {
				painter->setPen(line_pen);
			}

			// draw arrow for discrete value
			int arrow_width = u2px(1);
			QRect arrow_box{QPoint(0, 0), QSize(arrow_width, arrow_width / 2)};
			arrow_box.moveCenter(current_point);
			arrow_box.moveBottom(clip_rect.y() + clip_rect.height() - painter->pen().width());
			QLine arrow_line(arrow_box.center().x(), clip_rect.y(), arrow_box.center().x(), arrow_box.top());
			QLine arrow_line_half(arrow_line.x1(), (arrow_line.y1() + arrow_line.y2()) / 2, arrow_line.x1(), arrow_line.y2());
			painter->drawLine(arrow_line_half);
			QPainterPath path;
			path.moveTo(arrow_box.topLeft());
			path.lineTo(arrow_box.topRight());
			path.lineTo(arrow_box.center().x(), arrow_box.bottom());
			path.lineTo(arrow_box.topLeft());
			path.closeSubpath();

			painter->drawPath(path);
			if (!ch_style.isHideDiscreteValuesInfo()) {
				auto v = sampleValues(channel_ix, sample).value(KEY_SAMPLE_PRETTY_VALUE);
				bool shadowed_sample = false;
				if (last_x) {
					shadowed_sample = (current_point.x() - last_x.value()) < 5;
				}
				drawDiscreteValueInfo(painter, arrow_line, v, shadowed_sample, sample.isRepeated);
			}
			last_x = current_point.x();
		}
	}
	else {
		int interpolation = ch_style.interpolation();
		QPen steps_join_pen = line_pen;
		{
			steps_join_pen.setWidthF(line_pen.widthF() / 2);
			auto c = line_pen.color();
			c.setAlphaF(0.6F);
			steps_join_pen.setColor(c);
		}
		QColor line_area_color;
		if(ch_style.lineAreaStyle() == GraphChannel::Style::LineAreaStyle::Filled) {
			line_area_color = ch_style.lineAreaFillColor();
		}

		int sample_point_size = u2px(0.3);
		if(sample_point_size % 2 == 0) {
			sample_point_size++; // make sample point size odd to have it center-able
		}
		QFont not_available_font = m_style.font();
		not_available_font.setPointSizeF(not_available_font.pointSizeF() * 0.7);

		auto samples_cnt = samples.count();

		static constexpr int NO_X = std::numeric_limits<int>::min();
		struct SamePixelValue {
			int x = NO_X;
			int y1 = 0;
			int y2 = 0;
			int minY = 0;
			int maxY = 0;

			SamePixelValue() = default;
			SamePixelValue(int x_, int y_) : x(x_), y1(y_), y2(y_), minY(y_), maxY(y_) {}
			SamePixelValue(const QPoint &p) : x(p.x()), y1(p.y()), y2(p.y()), minY(p.y()), maxY(p.y()) {}
			bool isValid() const { return x != NO_X; }
			bool isValueNotAvailable() const { return shv::visu::timeline::isValueNotAvailable(y1); }
		};
		SamePixelValue prev_point;

		qsizetype ix1 = 0;
		auto ix1_opt = samples.lessTimeIndex(xrange.min);
		if (ix1_opt) {
			prev_point = sample2point(samples.at(ix1_opt.value()), channel_meta_type_id);
			ix1 = ix1_opt.value() + 1;
		}

		auto ix2_opt = samples.greaterTimeIndex(xrange.max);
		auto ix2 = ix2_opt.value_or(samples.count() - 1);
		Q_ASSERT(ix2 < samples_cnt);

		shvDebug() << "iterating samples from:" << ix1 << "to:" << ix2 << "cnt:" << (ix2 - ix1 + 1);
		int x_axis_y = sample2point(Sample{xrange.min, 0}, channel_meta_type_id).y();
		// we need one more point, because the previous one is painted
		// when current is going to be active
		// we cannot paint current point unless we know y-range for more same-pixel values
		// this is why the sample paint is one step delayed
		for (auto i = ix1; i <= ix2 + 1; ++i) { // iterate extra one more step to draw lines to the end of x axis
			shvDebug() << "processing sample on index:" << i;

			QPoint current_point;
			if(i == samples_cnt) {
				// create fake point, move it one pixel right do be sure
				// that fake point x is greater then prev_point.x
				// in other case prev point will not be painted but just updated
				current_point = QPoint{effective_dest_rect.right() + 1, prev_point.y2};
			}
			else {
				const Sample &s = samples.at(i);
				current_point = sample2point(s, channel_meta_type_id);
			}
			if(current_point.x() == prev_point.x) {
				prev_point.y2 = current_point.y();
				prev_point.minY = std::min(prev_point.minY, current_point.y());
				prev_point.maxY = std::max(prev_point.maxY, current_point.y());
			}
			else {
				if(prev_point.isValid()) {
					if(prev_point.isValueNotAvailable()) {
						if(interpolation == GraphChannel::Style::Interpolation::None) {
							painter->setPen(steps_join_pen);
							painter->drawLine(prev_point.x, effective_dest_rect.top(), prev_point.x, effective_dest_rect.bottom());
							drawCenterTopText(painter, QPoint{prev_point.x, effective_dest_rect.top()}, QStringLiteral("N/A"),
								not_available_font, line_pen.color().darker(400), line_pen.color());
						}
						else {
							// draw hashed area from prev to current x
							QRect rect = effective_dest_rect;
							rect.setLeft(prev_point.x);
							rect.setRight(current_point.x());
							QBrush brush(line_pen.color().lighter(), Qt::BDiagPattern);
							painter->fillRect(rect, brush);
						}
					}
					else {
						// paint prev sample ymin-ymax area
						if(prev_point.isValid() && prev_point.maxY != prev_point.minY) {
							painter->drawLine(prev_point.x, prev_point.minY, prev_point.x, prev_point.maxY);
						}
						if(isValueNotAvailable(current_point.y()) && interpolation != GraphChannel::Style::Interpolation::None) {
							if(line_area_color.isValid()) {
								QPoint top_left{prev_point.x, prev_point.y2};
								QPoint bottom_right{current_point.x(), x_axis_y};
								painter->fillRect(QRect{top_left, bottom_right}, line_area_color);
							}
							painter->setPen(line_pen);
							painter->drawLine(QPoint{prev_point.x, prev_point.y2}, QPoint{current_point.x(), prev_point.y2});
						}
						else if(interpolation == GraphChannel::Style::Interpolation::None) {
							if(line_area_color.isValid()) {
								// draw line from x axis to point
								QPoint p0{prev_point.x, x_axis_y};
								QPoint p1{prev_point.x, prev_point.maxY};
								painter->setPen(steps_join_pen);
								painter->drawLine(p0, p1);
							}
							painter->setBrush(line_pen.color());
							QRect r0{QPoint(), QSize{sample_point_size, sample_point_size}};
							r0.moveCenter(QPoint{prev_point.x, prev_point.y1});
							painter->drawEllipse(r0);
							if(prev_point.y1 != prev_point.y2) {
								r0.moveCenter(QPoint{prev_point.x, prev_point.y2});
								painter->drawEllipse(r0);
							}
						}
						else if(interpolation == GraphChannel::Style::Interpolation::Stepped) {
							// paint prev point and connection line to current one
							if(line_area_color.isValid()) {
								QPoint top_left{prev_point.x + 1, prev_point.y2};
								QPoint bottom_right{current_point.x(), x_axis_y};
								painter->fillRect(QRect{top_left, bottom_right}, line_area_color);
							}
							// draw vertical line lighter
							painter->setPen(steps_join_pen);
							painter->drawLine(QPoint{current_point.x(), prev_point.y2}, current_point);
							// draw horizontal line from prev point
							painter->setPen(line_pen);
							painter->drawLine(QPoint{prev_point.x, prev_point.y2}, QPoint{current_point.x(), prev_point.y2});
						}
						else if(interpolation == GraphChannel::Style::Interpolation::Line) {
							if(i < samples_cnt) {
								// connect real points only, not the fake one
								if(line_area_color.isValid()) {
									QPainterPath pp;
									pp.moveTo(QPoint{prev_point.x, prev_point.y2});
									pp.lineTo(current_point);
									pp.lineTo(QPoint{current_point.x(), x_axis_y});
									pp.lineTo(QPoint{prev_point.x, x_axis_y});
									pp.closeSubpath();
									painter->fillPath(pp, line_area_color);
								}
								painter->drawLine(QPoint{prev_point.x, prev_point.y2}, current_point);
							}
						}
					}
				}
				prev_point = current_point;
			}
		}
	}
	painter->restore();
}

void Graph::drawSamplesMinimap(QPainter *painter, int channel_ix, const DataRect &src_rect, const QRect &dest_rect, const GraphChannel::Style &channel_style)
{
	drawSamples(painter, channel_ix, src_rect, dest_rect, channel_style, false);
}

void Graph::drawCrossHairTimeMarker(QPainter *painter)
{
	if(!crossHairPos().isValid())
		return;
	auto crossbar_pos = crossHairPos().position;
	if(m_layout.xAxisRect.left() >= crossbar_pos.x() || m_layout.xAxisRect.right() <= crossbar_pos.x()) {
		return;
	}
	QColor color = m_style.colorCrossHair();
	timemsec_t time = posToTime(crossHairPos().position.x());

	int x = timeToPos(time);
	QPoint p1{x, m_layout.xAxisRect.top()};
	int tick_len = u2px(m_state.xAxis.tickLen)*2;
	{
		QRect r{0, 0, 2 * tick_len, tick_len};
		r.moveCenter(p1);
		r.moveBottom(p1.y());
		QPainterPath pp;
		pp.moveTo(r.topLeft());
		pp.lineTo(r.topRight());
		pp.lineTo(r.center().x(), r.bottom());
		pp.lineTo(r.topLeft());
		painter->fillPath(pp, color);
	}

	QString text = timeToStringTZ(time);

	p1.setY(p1.y() - tick_len);
	auto c_text = color;
	auto c_background = effectiveStyle().colorBackground();

	QFontMetrics fm(m_style.font());
	QRect br = fm.boundingRect(text);
	int inset = u2px(0.2) * 2;
	br.adjust(-inset, 0, inset, 0);
	if (p1.x() + br.width() / 2 > m_layout.xAxisRect.right()) {
		drawRightBottomText(painter, QPoint{m_layout.xAxisRect.right() - 1, p1.y() - tick_len / 2}, text, m_style.font(), c_text, c_background);
	}
	else if (p1.x() - br.width() / 2 < m_layout.xAxisRect.left()) {
		drawLeftBottomText(painter, QPoint{m_layout.xAxisRect.left(), p1.y() - tick_len / 2}, text, m_style.font(), c_text, c_background);
	}
	else {
		drawCenterBottomText(painter, p1 - QPoint{0, tick_len / 2}, text, m_style.font(), c_text, c_background);
	}
}

void Graph::drawCrossHair(QPainter *painter, int channel_ix)
{
	if(!crossHairPos().isValid())
		return;
	auto crossbar_pos = crossHairPos().position;
	const GraphChannel *ch = channelAt(channel_ix);
	if(ch->graphDataGridRect().left() >= crossbar_pos.x() || ch->graphDataGridRect().right() <= crossbar_pos.x()) {
		return;
	}
	painter->save();
	QColor color = m_style.colorCrossHair();
	QPen pen_solid;
	pen_solid.setColor(color);
	QPen pen_dash = pen_solid;
	QColor c50 = pen_solid.color();
	c50.setAlphaF(0.5);
	pen_dash.setColor(c50);
	pen_dash.setStyle(Qt::DashLine);
	painter->setPen(pen_dash);
	{
		/// draw vertical line
		QPoint p1{crossbar_pos.x(), ch->graphDataGridRect().top()};
		QPoint p2{crossbar_pos.x(), ch->graphDataGridRect().bottom()};
		painter->drawLine(p1, p2);
	}
	if(channel_ix == crossHairPos().channelIndex) {
		int d = u2px(0.4);
		QRect bulls_eye_rect(0, 0, d, d);
		bulls_eye_rect.moveCenter(crossbar_pos);
		/// draw horizontal line
		QPoint p1{ch->graphDataGridRect().left(), crossbar_pos.y()};
		QPoint p2{ch->graphDataGridRect().right(), crossbar_pos.y()};
		painter->drawLine(p1, p2);

		/// draw bulls-eye
		painter->setPen(pen_solid);
		painter->drawRect(bulls_eye_rect);

		{
			/// draw Y-marker
			int tick_len = u2px(m_state.xAxis.tickLen)*2;
			{
				QRect r{0, 0, tick_len, 2 * tick_len};
				r.moveCenter(p1);
				r.moveLeft(p1.x());

				QPainterPath pp;
				pp.moveTo(r.bottomRight());
				pp.lineTo(r.topRight());
				pp.lineTo(r.left(), r.center().y());
				pp.lineTo(r.bottomRight());
				painter->fillPath(pp, color);
			}
			/// draw Y value
			auto val = ch->posToValue(p1.y());
			auto c_text = color;
			auto c_background = effectiveStyle().colorBackground();
			c_background.setAlphaF(0.5);
			drawLeftCenterText(painter, p1 + QPoint{tick_len, 0}, QString::number(val), m_style.font(), c_text, c_background);
		}

		{
			/// draw info
			QString info_text;
			bool html = false;
			if (auto sel_rect = selectionRect(); sel_rect.isValid()) {
				/// show selection info
				auto ch1_ix = posToChannel(sel_rect.bottomLeft());
				auto ch2_ix = posToChannel(sel_rect.topLeft());

				if(ch1_ix && ch2_ix) {
					auto *ch1 = channelAt(ch1_ix.value());
					auto *ch2 = channelAt(ch2_ix.value());
					auto t1 = posToTime(sel_rect.left());
					auto t2 = posToTime(sel_rect.right());
					auto y1 = ch1->posToValue(sel_rect.bottom());
					auto y2 = ch2->posToValue(sel_rect.top());

					if (m_model->xAxisType() == GraphModel::XAxisType::Timeline) {
						info_text = tr("t1: %1").arg(timeToStringTZ(t1));
						info_text += '\n' + tr("duration: %1").arg(durationToString(t2 - t1));
					}
					else {
						info_text = tr("x1: %1").arg(timeToStringTZ(t1));
						info_text += '\n' + tr("width: %1").arg(durationToString(t2 - t1));
					}

					if(ch1 == ch2) {
						info_text += '\n' + tr("y1: %1").arg(y1);
						info_text += '\n' + tr("diff: %1").arg(y2 - y1);
					}
				}
			}
			else {
				/// show sample value
				QVariant qv = toolTipValues(crossbar_pos).value(KEY_SAMPLE_PRETTY_VALUE);
#if QT_VERSION_MAJOR >= 6
				if (qv.typeId() == QMetaType::QVariantList) {
#else
				if (qv.type() == QVariant::List) {
#endif
					auto l = qv.toList();
					if (l.count()) {
						info_text = R"(
							<head>
								<style>
									body { color: )" + c50.name() + R"(; }
									th { border-bottom: 1px solid )" + c50.name() + R"(; padding-left 5px; padding-right: 5px; }
									td { text-align: center; }
								</style>
							</head>
						)";
						info_text += "<body><table><tr>";
						for (int j = 0; j < l[0].toList().count(); ++j) {
							info_text += "<th>" + l[0].toList()[j].toString() + "</th>";
						}
						info_text += "</tr>";
						for (int i = 1; i < l.count(); ++i) {
							info_text += "<tr>";
							for (int j = 0; j < l[i].toList().count(); ++j) {
								info_text += "<td>" + l[i].toList()[j].toString() + "</td>";
							}
							info_text += "</tr>";
						}
						info_text += "</table></body>";
						html = true;
					}
				}
				else {
					QStringList lines;
	#if QT_VERSION_MAJOR >= 6
					if(qv.typeId() == QMetaType::QVariantMap) {
	#else
					if(qv.type() == QVariant::Map) {
	#endif
						auto m = qv.toMap();
						for(auto it = m.begin(); it != m.end(); ++it) {
							lines << it.key() + ": " + it.value().toString();
						}
					}
					else {
						lines << qv.toString();
					}
					info_text = lines.join('\n');
				}
			}
			if(!info_text.isEmpty()) {
				QRect info_rect;
				QTextDocument *doc = nullptr;
				if (html) {
					doc = new QTextDocument(this);
					doc->setDefaultFont(m_style.font());
					doc->setUndoRedoEnabled(false);
					doc->setHtml(info_text);
					doc->setDefaultTextOption(QTextOption(Qt::AlignLeft));
					info_rect = QRect(QPoint(0, 0), doc->documentLayout()->documentSize().toSize());
				}
				else {
					info_rect = QFontMetrics(m_style.font()).boundingRect(QRect(), Qt::AlignLeft, info_text);
				}

				info_rect.moveTopLeft(bulls_eye_rect.topLeft() + QPoint{20, 20});
				int offset = 5;
				auto r2 = info_rect.adjusted(-offset, 0, offset, 0);
				auto c = effectiveStyle().colorBackground();
				c.setAlphaF(0.5);

				if (r2.bottomRight().x() > m_layout.xAxisRect.right()) {
					r2.moveRight(m_layout.xAxisRect.right() - 1);
					info_rect.moveRight(m_layout.xAxisRect.right() - 1);
				}

				auto top = m_layout.xAxisRect.top() - m_layout.xAxisRect.height() - 2;
				if (r2.bottomRight().y() > top) {
					r2.moveBottom(top);
					info_rect.moveBottom(top);
				}

				painter->fillRect(r2, c);
				if (html) {
					painter->save();
					painter->translate(info_rect.topLeft());
					doc->drawContents(painter);
					painter->restore();
					delete doc;
				}
				else {
					painter->drawText(info_rect, info_text);
				}
				painter->drawRect(r2);
			}
		}
		{
			/// draw point on current value graph
			timemsec_t time = posToTime(crossbar_pos.x());
			Sample s = timeToSample(channel_ix, time);
			if(s.value.isValid()) {
				QPoint p = dataToPos(channel_ix, s);
				int dd = u2px(0.3);
				QRect rect(0, 0, dd, dd);
				rect.moveCenter(p);
				painter->fillRect(rect, color);
				rect.adjust(2, 2, -2, -2);
				painter->fillRect(rect, ch->m_effectiveStyle.colorBackground());
			}
		}
	}
	painter->restore();
}

void Graph::drawProbes(QPainter *painter, int channel_ix)
{
	const GraphChannel *ch = channelAt(channel_ix);

	for (ChannelProbe *p: m_channelProbes) {
		auto time = p->currentTime();
		int x = timeToPos(time);

		if ((time >= 0) && (x >= ch->graphAreaRect().left() && x <= ch->graphAreaRect().right())) {
			painter->save();
			QPen pen;
			auto d = u2pxf(0.1);
			pen.setWidthF(d);
			pen.setColor(p->color());
			painter->setPen(pen);
			QPoint p1{x, ch->graphAreaRect().top()};
			QPoint p2{x, ch->graphAreaRect().bottom()};
			painter->drawLine(p1, p2);
			painter->restore();
		}
	}
}

void Graph::drawSelection(QPainter *painter)
{
	if(m_state.selectionRect.isNull())
		return;
	QColor c = m_style.colorSelection();
	c.setAlphaF(0.3F);
	painter->fillRect(m_state.selectionRect, c);
}

void Graph::drawCurrentTime(QPainter *painter, int channel_ix)
{
	if(!m_state.currentTime.has_value()) {
		return;
	}

	int x = timeToPos(m_state.currentTime.value());
	const GraphChannel *ch = channelAt(channel_ix);
	if(ch->graphAreaRect().left() > x || ch->graphAreaRect().right() < x)
		return;

	painter->save();
	QPen pen;
	auto color = m_style.colorCurrentTime();
	auto d = u2pxf(0.2);
	pen.setWidthF(d);
	pen.setColor(color);
	painter->setPen(pen);
	QPoint p1{x, ch->graphAreaRect().top()};
	QPoint p2{x, ch->graphAreaRect().bottom()};
	painter->drawLine(p1, p2);
	painter->restore();
}

void Graph::drawCurrentTimeMarker(QPainter *painter, time_t time)
{
	QColor color = m_style.colorCurrentTime();
	int x = timeToPos(time);
	QPoint p1{x, m_layout.xAxisRect.top()};
	int tick_len = u2px(m_state.xAxis.tickLen)*2;
	{
		QRect r{0, 0, 2 * tick_len, tick_len};
		r.moveCenter(p1);
		r.moveTop(p1.y());
		QPainterPath pp;
		pp.moveTo(r.bottomLeft());
		pp.lineTo(r.bottomRight());
		pp.lineTo(r.center().x(), r.top());
		pp.lineTo(r.bottomLeft());
		painter->fillPath(pp, color);
	}
	QString text = timeToStringTZ(time);
	p1.setY(p1.y() + tick_len);
	drawCenterTopText(painter, p1, text, m_style.font(), color.darker(400), color);
}

QString Graph::timeToStringTZ(timemsec_t time) const
{
	if (m_model->xAxisType() == GraphModel::XAxisType::Timeline) {
		QDateTime dt = QDateTime::fromMSecsSinceEpoch(time);
	#if QT_CONFIG(timezone)
		if(m_timeZone.isValid())
			dt = dt.toTimeZone(m_timeZone);
	#endif
		QString text = dt.toString(Qt::ISODate);
		return text;
	}

	return QString::number(time);
}

void Graph::saveVisualSettings(const QString &settings_id, const QString &name) const
{
	QSettings settings;
	settings.beginGroup(USER_PROFILES_KEY);
	settings.beginGroup(m_settingsUserName);
	settings.beginGroup(SITES_KEY);
	settings.beginGroup(settings_id);
	settings.beginGroup(VIEWS_KEY);
	settings.setValue(name, visualSettings().toJson());
}

void Graph::loadVisualSettings(const QString &settings_id, const QString &name)
{
	QSettings settings;
	settings.beginGroup(USER_PROFILES_KEY);
	settings.beginGroup(m_settingsUserName);
	settings.beginGroup(SITES_KEY);
	settings.beginGroup(settings_id);
	settings.beginGroup(VIEWS_KEY);
	VisualSettings vs = VisualSettings::fromJson(settings.value(name).toString());
	vs.name = settings_id;
	setVisualSettingsAndChannelFilter(vs);
}

void Graph::deleteVisualSettings(const QString &settings_id, const QString &name) const
{
	QSettings settings;
	settings.beginGroup(USER_PROFILES_KEY);
	settings.beginGroup(m_settingsUserName);
	settings.beginGroup(SITES_KEY);
	settings.beginGroup(settings_id);
	settings.beginGroup(VIEWS_KEY);
	settings.remove(name);
}

QStringList Graph::savedVisualSettingsNames(const QString &settings_id) const
{
	QSettings settings;
	settings.beginGroup(USER_PROFILES_KEY);
	settings.beginGroup(m_settingsUserName);
	settings.beginGroup(SITES_KEY);
	settings.beginGroup(settings_id);
	settings.beginGroup(VIEWS_KEY);
	return settings.childKeys();
}

QString Graph::VisualSettings::toJson() const
{
	QJsonArray settings;

	for (int i = 0; i < channels.count(); ++i) {
		settings << QJsonObject {
						{ "shvPath", channels[i].shvPath },
						{ "style", QJsonObject::fromVariantMap(channels[i].style) }
					};
		}
	return QJsonDocument(QJsonObject{{ "channels", settings }}).toJson(QJsonDocument::Compact);
}

Graph::VisualSettings Graph::VisualSettings::fromJson(const QString &json)
{
	VisualSettings settings;

	if (!json.isEmpty()) {
		QJsonParseError parse_error;
		QJsonArray array = QJsonDocument::fromJson(json.toUtf8(), &parse_error).object()["channels"].toArray();
		if (parse_error.error == QJsonParseError::NoError) {
			for (int i = 0; i < array.count(); ++i) {
				QJsonObject item = array[i].toObject();
				settings.channels << VisualSettings::Channel({
											 .shvPath = item["shvPath"].toString(),
											 .style = item["style"].toVariant().toMap()
										 });
			}
		}
		else {
			shvWarning() << "Error on parsing user settings" << parse_error.errorString();
		}
	}

	return settings;
}

void Graph::applyZoomRange(const ZoomRange &r)
{
	if (r.xRange.isValid()) {
		setXRangeZoom(r.xRange.normalized());
	}
	if (r.yRange.isValid()) {
		setYRangeZoom(r.channelIx, r.yRange.normalized());
	}
}

void Graph::pushZoomRange(const ZoomRange &r)
{
	m_zoomStack.append(r);
	applyZoomRange(r);
}

void Graph::popZoomRange()
{
	if (m_zoomStack.isEmpty()) {
		return;
	}
	auto current_zoom = m_zoomStack.takeLast();
	if (m_zoomStack.isEmpty()) {
		resetYZoom(current_zoom.channelIx);
		resetXZoom();
		return;
	}
	if (auto it = std::find_if(m_zoomStack.rbegin(), m_zoomStack.rend(),
							[chix = current_zoom.channelIx](const auto &zoom) {
								return zoom.channelIx == chix;
							});
			it != m_zoomStack.rend())
	{
		// restore current channel zoom to previous one
		setYRangeZoom(it->channelIx, it->yRange);
	} else {
		resetYZoom(current_zoom.channelIx);
	}
	applyZoomRange(m_zoomStack.last());
}

Graph::XAxis::XAxis() = default;
Graph::XAxis::XAxis(timemsec_t t, int se, LabelScale f)
	: tickInterval(t)
	, subtickEvery(se)
	, labelScale(f)
{
}

bool Graph::XAxis::isValid() const
{
	return tickInterval > 0;
}

}
