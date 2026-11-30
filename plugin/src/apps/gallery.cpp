// Gallery app: the phone's photos and the game's photo mode photos, grouped into albums by place. The album list opens
// a masonry grid (newest first, a header per day), Enter on a photo opens it full size; Enter twice deletes it (to the
// Recycle Bin). Pictures are decoded on worker threads (own lock); a finished one bumps Seq so the system redraws.

#include "apps/apps.h"
#include "gallery.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using Clock = std::chrono::steady_clock;

	enum Screen
	{
		kAlbums = 0,
		kGrid,
		kPhoto,
	};

	const char* kFilters[] = { "全部", "手机", "拍照模式" };

	struct Album
	{
		std::string      title;   // place, Tr("全部照片") or Tr("未知位置")
		std::string      sub;     // star system
		std::vector<int> photos;  // indexes into the photo list, newest first
	};

	struct Thumb
	{
		std::vector<std::uint8_t> px;  // RGBA8; empty = could not be decoded
		int                       w = 0, h = 0;
	};

	// ---- decoding (worker threads): everything here is under g_imgLock; a finished picture bumps g_seq ----
	std::mutex            g_imgLock;
	std::atomic_uint32_t  g_seq{ 0 };
	// the open photo
	std::wstring              g_imgPath;  // photo in g_img (or being loaded)
	std::vector<std::uint8_t> g_img;      // RGBA8; empty = could not be opened
	int                       g_imgW = 0, g_imgH = 0, g_imgMaxW = 0, g_imgMaxH = 0;
	bool                      g_imgLoading = false;
	// grid thumbnails: one worker, newest request first
	std::map<std::wstring, Thumb> g_thumbs;
	std::deque<std::wstring>      g_thumbQueue;
	std::set<std::wstring>        g_thumbPending;
	int                           g_thumbWidth = 0;  // tile width the cache was decoded for
	std::condition_variable       g_thumbCv;
	bool                          g_thumbWorker = false;

	void ThumbWorker()
	{
		for (;;) {
			std::wstring path;
			int          width = 0;
			{
				std::unique_lock lk(g_imgLock);
				g_thumbCv.wait(lk, [] { return !g_thumbQueue.empty(); });
				path = g_thumbQueue.back();  // the newest request is on screen now
				g_thumbQueue.pop_back();
				width = g_thumbWidth;
			}
			Thumb t;
			if (!Gallery::Load(path, width, width * 3, t.px, t.w, t.h)) t.px.clear();
			{
				std::lock_guard lk(g_imgLock);
				g_thumbPending.erase(path);
				if (width == g_thumbWidth) {
					if (g_thumbs.size() > 240) g_thumbs.clear();  // simple bound: about 240 x 50 KB
					g_thumbs[path] = std::move(t);
				}
			}
			++g_seq;
		}
	}

	// (g_imgLock held) the thumbnail of a_path, or nullptr after queueing it
	const Thumb* ThumbFor(const std::wstring& a_path, int a_width)
	{
		if (a_width != g_thumbWidth) {
			g_thumbs.clear();
			g_thumbQueue.clear();
			g_thumbPending.clear();
			g_thumbWidth = a_width;
		}
		if (const auto it = g_thumbs.find(a_path); it != g_thumbs.end()) return &it->second;
		if (g_thumbPending.insert(a_path).second) {
			g_thumbQueue.push_back(a_path);
			if (!g_thumbWorker) {
				g_thumbWorker = true;
				std::thread(ThumbWorker).detach();
			}
			g_thumbCv.notify_one();
		}
		return nullptr;
	}

	// day of a photo for the grid's section headers: in-game date when tagged, else the real-world capture date
	std::string DayOf(const Gallery::Photo& a_p)
	{
		if (a_p.tagged && !a_p.geo.date.empty()) {
			const auto sp = a_p.geo.date.rfind(' ');  // "<date> 14:05"
			return sp == std::string::npos ? a_p.geo.date : a_p.geo.date.substr(0, sp);
		}
		return a_p.caption.size() >= 10 ? a_p.caption.substr(0, 10) : std::string(Tr("未知日期"));
	}

	class GalleryApp final : public OS::App
	{
	public:
		GalleryApp() : App({ "gallery", "相册", "册", 0xE8B9, 0.15f }) {}  // Picture icon

		void OnOpen() override
		{
			Reload();
			m_album = 0;
			m_index = 0;
			m_confirm = false;
		}

		unsigned Seq() const override { return g_seq.load(); }  // a picture finished decoding

		bool OnKey(OS::Key a_key) override
		{
			switch (Screen()) {
			case kAlbums: return AlbumsKey(a_key);
			case kGrid: return GridKey(a_key);
			default: return PhotoKey(a_key);
			}
		}

		void Draw(Canvas& c, int a_top) override
		{
			switch (Screen()) {
			case kAlbums: DrawAlbums(c, a_top); break;
			case kGrid: DrawGrid(c, a_top); break;
			default: DrawPhoto(c, a_top); break;
			}
		}

	private:
		struct GridItem
		{
			int x = 0, y = 0, w = 0, h = 0;
		};

		std::vector<Gallery::Photo>      m_photos;
		std::vector<Album>               m_albums;
		std::vector<std::wstring>        m_files;  // display paths of the open album
		std::vector<std::pair<int, int>> m_dims;   // picture size of each m_files entry (0, 0 = unknown)
		int                              m_filter = 0;  // kFilters index
		int                              m_album = 0;   // selected album
		int                              m_index = 0;   // selected photo in the open album (0 = newest)
		bool                             m_confirm = false;  // Enter pressed once on a photo: the next Enter deletes
		// grid layout of the last draw: content coordinates, y = 0 at the top of the list
		std::vector<GridItem> m_grid;
		bool                  m_gridReset = true;  // next draw: jump to the selection without scrolling
		float                 m_gridFrom = 0, m_gridTo = 0;
		bool                  m_gridAnim = false;
		Clock::time_point     m_gridStart{};

		// group the photos into albums by place: "全部照片", then places (newest first), then "未知位置"
		void BuildAlbums()
		{
			m_albums.clear();
			Album              all{ Tr("全部照片"), "", {} };
			Album              unknown{ Tr("未知位置"), Tr("没有位置记录的照片"), {} };
			std::vector<Album> places;
			for (int i = 0; i < int(m_photos.size()); ++i) {
				const auto& p = m_photos[i];
				if ((m_filter == 1 && p.source != Gallery::Source::kPhone) || (m_filter == 2 && p.source != Gallery::Source::kPhotoMode)) {
					continue;
				}
				all.photos.push_back(i);
				const auto title = p.tagged ? Gallery::PlaceTitle(p.geo) : std::string{};
				if (title.empty()) {
					unknown.photos.push_back(i);
					continue;
				}
				auto it = std::find_if(places.begin(), places.end(), [&](const Album& a) { return a.title == title; });
				if (it == places.end()) {
					places.push_back({ title, p.geo.system, {} });
					it = places.end() - 1;
				}
				it->photos.push_back(i);
			}
			if (all.photos.empty()) return;
			m_albums.push_back(std::move(all));
			for (auto& a : places) m_albums.push_back(std::move(a));
			if (!unknown.photos.empty()) m_albums.push_back(std::move(unknown));
		}

		void Reload()
		{
			m_photos = Gallery::List();
			BuildAlbums();
		}

		const Album& CurAlbum() const { return m_albums[std::size_t(std::clamp(m_album, 0, int(m_albums.size()) - 1))]; }

		// the open album's display paths and picture sizes
		void OpenAlbum()
		{
			m_files.clear();
			m_dims.clear();
			if (m_albums.empty()) return;
			for (const int i : CurAlbum().photos) {
				m_files.push_back(m_photos[i].display);
				int w = 0, h = 0;
				if (!Gallery::Size(m_photos[i].display, w, h)) w = h = 0;
				m_dims.emplace_back(w, h);
			}
		}

		bool AlbumsKey(OS::Key a_key)
		{
			const int n = int(m_albums.size());
			switch (a_key) {
			case OS::Key::kUp:
				if (n) m_album = (m_album + n - 1) % n;
				return true;
			case OS::Key::kDown:
				if (n) m_album = (m_album + 1) % n;
				return true;
			case OS::Key::kLeft:
			case OS::Key::kRight:
				m_filter = (m_filter + (a_key == OS::Key::kRight ? 1 : 2)) % 3;
				BuildAlbums();
				m_album = 0;
				return true;
			case OS::Key::kEnter:
				if (!n) return false;
				OpenAlbum();
				m_index = 0;
				m_confirm = false;
				m_gridReset = true;
				Push(kGrid);
				return true;
			default: return false;
			}
		}

		bool GridKey(OS::Key a_key)
		{
			const int  n = int(m_files.size());
			const bool laid = int(m_grid.size()) == n;
			auto       centre = [](const GridItem& a) { return a.y + a.h / 2; };
			switch (a_key) {
			case OS::Key::kUp:
			case OS::Key::kDown: {
				if (!n) return true;
				if (!laid) {
					m_index = std::clamp(m_index + (a_key == OS::Key::kDown ? 1 : -1), 0, n - 1);
					return true;
				}
				// the nearest photo above / below in the same column
				const auto& cur = m_grid[std::size_t(std::clamp(m_index, 0, n - 1))];
				int         best = -1;
				for (int i = 0; i < n; ++i) {
					const auto& it = m_grid[std::size_t(i)];
					if (it.x != cur.x) continue;
					const bool ok = a_key == OS::Key::kDown ? it.y > cur.y : it.y < cur.y;
					if (ok && (best < 0 || std::abs(it.y - cur.y) < std::abs(m_grid[std::size_t(best)].y - cur.y))) best = i;
				}
				if (best >= 0) m_index = best;
				return true;
			}
			case OS::Key::kLeft:
			case OS::Key::kRight: {
				if (!n) return true;
				const int step = a_key == OS::Key::kRight ? 1 : -1;
				if (!laid) {
					m_index = std::clamp(m_index + step, 0, n - 1);
					return true;
				}
				// the next column over, nearest in height; past the outer column: the previous / next photo in time
				const auto& cur = m_grid[std::size_t(std::clamp(m_index, 0, n - 1))];
				int         nextX = -1;
				for (const auto& it : m_grid) {
					if (step > 0 ? it.x > cur.x && (nextX < 0 || it.x < nextX) : it.x < cur.x && (nextX < 0 || it.x > nextX)) nextX = it.x;
				}
				int best = -1;
				for (int i = 0; nextX >= 0 && i < n; ++i) {
					const auto& it = m_grid[std::size_t(i)];
					if (it.x != nextX) continue;
					if (best < 0 || std::abs(centre(it) - centre(cur)) < std::abs(centre(m_grid[std::size_t(best)]) - centre(cur))) best = i;
				}
				m_index = best >= 0 ? best : std::clamp(m_index + step, 0, n - 1);
				return true;
			}
			case OS::Key::kEnter:
				if (!n) return false;
				m_confirm = false;
				Push(kPhoto);
				return true;
			default: return false;
			}
		}

		bool PhotoKey(OS::Key a_key)
		{
			const int  n = int(m_files.size());
			const bool confirm = m_confirm;
			m_confirm = false;  // any other key cancels a pending delete
			switch (a_key) {
			case OS::Key::kLeft:
			case OS::Key::kUp:
				if (n) m_index = (m_index + n - 1) % n;
				return true;
			case OS::Key::kRight:
			case OS::Key::kDown:
				if (n) m_index = (m_index + 1) % n;
				return true;
			case OS::Key::kEnter: {
				if (!n || m_albums.empty()) return false;
				if (!confirm) {
					m_confirm = true;
					return true;
				}
				const auto& album = CurAlbum();
				const auto  title = album.title;
				const bool  ok = Gallery::Delete(m_photos[album.photos[std::size_t(std::clamp(m_index, 0, int(album.photos.size()) - 1))]]);
				OS::Log("gallery: %s", ok ? "photo moved to the Recycle Bin" : "delete FAILED");
				Reload();
				// stay in the same album if it still has photos, else back to the album list
				const auto it = std::find_if(m_albums.begin(), m_albums.end(), [&](const Album& a) { return a.title == title; });
				if (it == m_albums.end()) {
					m_album = 0;
					Pop();
					Pop();
				} else {
					m_album = int(it - m_albums.begin());
					OpenAlbum();
					m_index = std::clamp(m_index, 0, std::max(0, int(m_files.size()) - 1));
				}
				return true;
			}
			default: return false;
			}
		}

		// album list: place, star system, photo count
		void DrawAlbums(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   n = int(m_albums.size());
			const int   bottom = Prompts(c, { { "↑↓", Tr("选择") }, { "←→", Tr(kFilters[m_filter]) }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			char        note[32];
			std::snprintf(note, sizeof(note), Tr("%d 张"), n ? int(m_albums[0].photos.size()) : 0);
			int         y = Header(c, a_y, Tr("相册"), note);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("还没有照片"), std::max(16.0f, H * 0.05f), kText);
				TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("手机相机或拍照模式拍的照片会出现在这里"), sf, kDim);
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			const int sel = std::clamp(m_album, 0, n - 1);
			// keep the selection visible
			const int visible = std::max(1, (limit - y) / rowH);
			const int first = std::clamp(sel - visible + 1, 0, std::max(0, n - visible));
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
			for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
				if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
				const auto& a = m_albums[std::size_t(i)];
				const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				RowMark(i, y);
				const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				// pin mark for place albums
				const bool place = i > 0 && a.title != Tr("未知位置");
				int        tx = pad + inner;
				if (place) {
					Rect(c, tx, y + int(f * 0.3f), int(f * 0.28f), int(f * 0.75f), on ? kSelText : kStripe[1]);
					tx += int(f * 0.6f);
				}
				char count[16];
				std::snprintf(count, sizeof(count), "%d", int(a.photos.size()));
				const int cw = TextWidth(count, f);
				Text(c, tx, y + int(H * 0.008f), Fit(a.title, f, c.w - pad - inner - tx - cw - inner).c_str(), f, fg);
				Text(c, c.w - pad - inner - cw, y + int(H * 0.008f), count, f, dim);
				const std::string sub = i == 0 ? std::string(Tr(kFilters[m_filter])) + Tr("照片") : (a.sub.empty() ? "—" : a.sub);
				Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(sub, sf, c.w - pad - inner - tx).c_str(), sf, dim);
				y += rowH;
			}
		}

		// one photo of the open album; decoded on a worker thread
		void DrawPhoto(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const float f = std::max(12.0f, H * 0.034f);
			const int   n = int(m_files.size());
			const int   bottom = n ? Prompts(c, { { "←→", Tr("翻看") }, { "Enter", m_confirm ? Tr("确认删除") : Tr("删除") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			if (!n || m_albums.empty()) {
				const int y = Header(c, a_y, Tr("相册"));
				TextCentered(c, c.w / 2, y + int(H * 0.15f), Tr("这个相册是空的"), std::max(16.0f, H * 0.05f), kText);
				return;
			}
			const auto& album = CurAlbum();
			const int   idx = std::clamp(m_index, 0, n - 1);
			const auto& path = m_files[std::size_t(idx)];
			const auto& photo = m_photos[album.photos[std::size_t(std::clamp(idx, 0, int(album.photos.size()) - 1))]];
			const int   infoH = int(f * 4.4f);
			const int   vx = int(W * 0.03f), vy = a_y + int(H * 0.02f);
			const int   vw = c.w - 2 * vx, vh = bottom - vy - infoH - int(H * 0.015f);
			Rect(c, vx, vy, vw, vh, { 0, 0, 0 }, 0.85f);
			{
				std::lock_guard lk(g_imgLock);
				const bool current = g_imgPath == path && g_imgMaxW == vw && g_imgMaxH == vh;
				if (current && !g_imgLoading) {
					if (g_img.empty()) {
						TextCentered(c, c.w / 2, vy + vh / 2 - int(f), Tr("无法打开"), f * 1.2f, kWarn);
					} else {
						const int ox = vx + (vw - g_imgW) / 2, oy = vy + (vh - g_imgH) / 2;
						for (int y = 0; y < g_imgH && oy + y < c.h; ++y) {
							std::memcpy(&c.px[(std::size_t(oy + y) * c.w + ox) * 4], &g_img[std::size_t(y) * g_imgW * 4], std::size_t(g_imgW) * 4);
						}
					}
				} else {
					TextCentered(c, c.w / 2, vy + vh / 2 - int(f), Tr("加载中…"), f * 1.2f, kDim);
					if (!g_imgLoading) {
						g_imgLoading = true;
						g_imgPath = path;
						g_imgMaxW = vw;
						g_imgMaxH = vh;
						std::thread([path, vw, vh] {
							std::vector<std::uint8_t> px;
							int                       w = 0, h = 0;
							if (!Gallery::Load(path, vw, vh, px, w, h)) px.clear();
							{
								std::lock_guard lk2(g_imgLock);
								if (g_imgPath == path) {
									g_img = std::move(px);
									g_imgW = w;
									g_imgH = h;
								}
								g_imgLoading = false;
							}
							++g_seq;  // redraw (also starts the next load if the selection moved meanwhile)
						}).detach();
					}
				}
			}
			Brackets(c, vx, vy, vw, vh, int(std::min(vw, vh) * 0.08f), 3, kText);
			// source badge on the photo
			const char* src = photo.source == Gallery::Source::kPhone ? Tr("手机") : Tr("拍照模式");
			const int   bw = TextWidth(src, f * 0.8f) + int(f * 0.8f);
			Rect(c, vx + int(f * 0.5f), vy + int(f * 0.5f), bw, int(f * 1.3f), kBgTop, 0.8f);
			Text(c, vx + int(f * 0.9f), vy + int(f * 0.62f), src, f * 0.8f, kText);
			// info: counter + time, then place (the album key) and GPS
			const int pad = vx;
			int       ty = vy + vh + int(H * 0.012f);
			char      count[32];
			std::snprintf(count, sizeof(count), "%02d / %02d", idx + 1, n);
			Text(c, pad, ty, count, f, kText);
			if (m_confirm) {
				const char* warn = Tr("再按 Enter 删除（移到回收站）");
				Text(c, c.w - pad - TextWidth(warn, f), ty, warn, f, kWarn);
			} else {
				const auto& cap = photo.tagged && !photo.geo.date.empty() ? photo.geo.date : photo.caption;
				Text(c, c.w - pad - TextWidth(cap.c_str(), f), ty, cap.c_str(), f, kDim);
			}
			ty += int(f * 1.45f);
			const auto  place = photo.tagged ? Gallery::PlaceTitle(photo.geo) : std::string{};
			std::string where = place.empty() ? Tr("位置未知") : place;
			if (photo.tagged && !photo.geo.system.empty()) where += Tr("，") + photo.geo.system;
			Rect(c, pad, ty + int(f * 0.25f), int(f * 0.28f), int(f * 0.8f), place.empty() ? kDim : kStripe[1]);
			Text(c, pad + int(f * 0.6f), ty, Fit(where, f, c.w - 2 * pad - int(f * 0.6f)).c_str(), f, place.empty() ? kDim : kText);
			ty += int(f * 1.4f);
			const auto gps = photo.tagged ? Gallery::GpsText(photo.geo) : std::string{};
			Text(c, pad + int(f * 0.6f), ty, gps.empty() ? Tr("GPS 无信号") : ("GPS  " + gps).c_str(), f * 0.85f, kDim);
		}

		// one album as a masonry grid: newest first, a header for each day, each photo in the shorter column at its own
		// aspect; the selection frame slides and the list scrolls smoothly to keep it in view
		void DrawGrid(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   n = int(m_files.size());
			const int   bottom = n ? Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("查看") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			if (!n || m_albums.empty()) {
				const int y = Header(c, a_y, Tr("相册"));
				TextCentered(c, c.w / 2, y + int(H * 0.15f), Tr("这个相册是空的"), std::max(16.0f, H * 0.05f), kText);
				return;
			}
			const auto& album = CurAlbum();
			char        note[32];
			std::snprintf(note, sizeof(note), Tr("%d 张"), n);
			const float tf = std::max(18.0f, H * 0.062f);
			const int   top = Header(c, a_y, Fit(album.title, tf, int(c.w * 0.62f)).c_str(), note);
			const int   viewH = std::max(1, bottom - int(H * 0.01f) - top);
			// layout (content coordinates)
			const int   cols = W > H ? 3 : 2;
			const int   gap = std::max(4, int(W * 0.02f));
			const int   colW = (c.w - 2 * pad - (cols - 1) * gap) / cols;
			const float hf = std::max(11.0f, H * 0.032f);
			const int   headH = int(hf * 1.8f);
			struct Head
			{
				int         y;
				std::string text;
			};
			std::vector<Head> heads;
			std::vector<int>  colY(std::size_t(cols), 0);
			m_grid.assign(std::size_t(n), {});
			std::string day;
			for (int i = 0; i < n && i < int(album.photos.size()); ++i) {
				const auto& p = m_photos[album.photos[std::size_t(i)]];
				const auto  d = DayOf(p);
				if (i == 0 || d != day) {  // new day: below every column
					day = d;
					int y0 = *std::max_element(colY.begin(), colY.end());
					if (i > 0) y0 += gap;
					heads.push_back({ y0, d });
					std::fill(colY.begin(), colY.end(), y0 + headH);
				}
				const auto [pw, ph] = i < int(m_dims.size()) ? m_dims[std::size_t(i)] : std::pair<int, int>{ 0, 0 };
				const float aspect = pw > 0 && ph > 0 ? float(ph) / float(pw) : 0.5625f;
				const int   h = std::clamp(int(colW * aspect), colW / 2, colW * 2);
				const int   col = int(std::min_element(colY.begin(), colY.end()) - colY.begin());
				m_grid[std::size_t(i)] = { pad + col * (colW + gap), colY[std::size_t(col)], colW, h };
				colY[std::size_t(col)] += h + gap;
			}
			const int total = *std::max_element(colY.begin(), colY.end());
			// scroll: keep the selection (and its day header) in view
			const int   sel = std::clamp(m_index, 0, n - 1);
			const auto& si = m_grid[std::size_t(sel)];
			const float maxScroll = float(std::max(0, total - viewH));
			float       target = m_gridReset ? 0.0f : m_gridTo;
			if (si.y - headH < target) target = float(si.y - headH);
			if (si.y + si.h + gap > target + viewH) target = float(si.y + si.h + gap - viewH);
			target = std::clamp(target, 0.0f, maxScroll);
			const auto now = Clock::now();
			float      scroll = target;
			if (m_gridReset) {
				m_gridReset = false;
				m_gridTo = m_gridFrom = target;
				m_gridAnim = false;
			} else {
				float cur = m_gridTo;
				if (m_gridAnim) {
					const float t = std::chrono::duration<float>(now - m_gridStart).count() / kScrollSeconds;
					cur = t >= 1.0f ? m_gridTo : m_gridFrom + (m_gridTo - m_gridFrom) * Spring(t);
					if (t >= 1.0f) m_gridAnim = false;
				}
				if (target != m_gridTo) {
					m_gridFrom = cur;
					m_gridTo = target;
					m_gridStart = now;
					m_gridAnim = true;
				}
				scroll = cur;
			}
			if (m_gridAnim) KeepDrawing();
			const int oy = top - int(std::lround(scroll));
			c.clipY0 = top;
			c.clipY1 = top + viewH;
			for (const auto& h : heads) {
				if (oy + h.y > top + viewH || oy + h.y + headH < top) continue;
				Text(c, pad, oy + h.y + int(hf * 0.2f), h.text.c_str(), hf, kStripe[1]);
				const int tw = TextWidth(h.text.c_str(), hf) + int(hf * 0.6f);
				Rect(c, pad + tw, oy + h.y + int(hf * 0.82f), c.w - 2 * pad - tw, 1, kLine);
			}
			{
				std::lock_guard lk(g_imgLock);
				for (int i = 0; i < n; ++i) {
					const auto& it = m_grid[std::size_t(i)];
					const int   y = oy + it.y;
					if (y > top + viewH || y + it.h < top) continue;
					Rect(c, it.x, y, it.w, it.h, kPanel);
					const Thumb* t = ThumbFor(m_files[std::size_t(i)], colW);
					if (!t || t->px.empty()) {
						if (t) TextCentered(c, it.x + it.w / 2, y + it.h / 2 - int(hf * 0.6f), "×", hf, kDim);
						continue;
					}
					// centre the decoded picture in the tile (cropped when the tile is shorter)
					const int dx = it.x + (it.w - t->w) / 2, dy = y + (it.h - t->h) / 2;
					const int x0 = std::max(it.x, dx), x1 = std::min({ it.x + it.w, dx + t->w, c.w });
					const int y0 = std::max({ y, dy, top, 0 }), y1 = std::min({ y + it.h, dy + t->h, top + viewH, c.h });
					for (int yy = y0; yy < y1 && x1 > x0; ++yy) {
						std::memcpy(&c.px[(std::size_t(yy) * c.w + x0) * 4], &t->px[(std::size_t(yy - dy) * t->w + (x0 - dx)) * 4],
							std::size_t(x1 - x0) * 4);
					}
				}
			}
			// selection frame (content coordinates, so it does not lag behind the scroll)
			const FRect box = SelBox(SelId(), { si.x, si.y, si.w, si.h });
			const int   b = std::max(3, int(W * 0.006f));
			Frame(c, int(std::lround(box.x)) - b, oy + int(std::lround(box.y)) - b, int(std::lround(box.w)) + 2 * b,
				int(std::lround(box.h)) + 2 * b, b, kSelBg);
			c.clipY0 = 0;
			c.clipY1 = 1 << 30;
			// scroll bar
			if (total > viewH) {
				const int bh = std::max(int(H * 0.04f), viewH * viewH / total);
				const int by = top + int((viewH - bh) * (scroll / std::max(1.0f, maxScroll)));
				Rect(c, c.w - pad / 2 - 1, by, 2, bh, kDim, 0.8f);
			}
		}
	};
}

namespace Apps
{
	OS::App& GalleryApp()
	{
		static ::GalleryApp app;
		return app;
	}
}
