#include "os/images.h"

#include "gallery.h"
#include "gamefiles.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <iterator>
#include <deque>
#include <list>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>

namespace
{
	using Key = std::tuple<std::wstring, int, int>;  // path, max width, max height

	constexpr std::size_t kBudget = 48u << 20;  // decoded bytes kept (about 400 grid tiles or 60 full-screen photos)

	struct Entry
	{
		std::shared_ptr<const Images::Image> image;
		std::list<Key>::iterator             lru;
	};

	std::mutex              g_lock;  // guards everything below
	std::condition_variable g_wake;
	std::map<Key, Entry>    g_cache;
	std::list<Key>          g_lru;  // least recently used first
	std::size_t             g_bytes = 0;
	std::deque<Key>         g_queue;  // requests; the newest (back) is decoded first: it is on screen now
	bool                    g_worker = false;
	std::atomic_uint32_t    g_seq{ 0 };

	std::size_t Bytes(const Images::Image& a_img) { return a_img.px.size() + sizeof(Images::Image); }

	// g_lock held
	void Trim()
	{
		while (g_bytes > kBudget && !g_lru.empty()) {
			const auto it = g_cache.find(g_lru.front());
			g_lru.pop_front();
			if (it == g_cache.end()) continue;
			g_bytes -= Bytes(*it->second.image);
			g_cache.erase(it);
		}
	}

	void Worker()
	{
		for (;;) {
			Key key;
			{
				std::unique_lock lk(g_lock);
				g_wake.wait(lk, [] { return !g_queue.empty(); });
				key = std::move(g_queue.back());
				g_queue.pop_back();
				if (g_cache.contains(key)) continue;  // asked twice
			}
			auto img = std::make_shared<Images::Image>();
			const auto& [path, maxW, maxH] = key;
			// "game:<companion>" = the game's own portrait of them, else a photo's path
			const bool ok = path.starts_with(L"game:") ? GameFiles::Portrait({ path.begin() + 5, path.end() }, std::max(maxW, maxH), img->px, img->w, img->h) :
			                                             Gallery::Load(path, maxW, maxH, img->px, img->w, img->h);
			if (!ok) *img = {};
			{
				std::lock_guard lk(g_lock);
				if (g_cache.contains(key)) continue;  // decoded meanwhile by an earlier request
				g_lru.push_back(key);
				g_bytes += Bytes(*img);
				g_cache[key] = { std::move(img), std::prev(g_lru.end()) };
				Trim();
			}
			++g_seq;
		}
	}
}

namespace Images
{
	std::shared_ptr<const Image> Get(const std::wstring& a_path, int a_maxW, int a_maxH)
	{
		if (a_path.empty() || a_maxW <= 0 || a_maxH <= 0) return nullptr;
		Key             key{ a_path, a_maxW, a_maxH };
		std::lock_guard lk(g_lock);
		if (const auto it = g_cache.find(key); it != g_cache.end()) {
			g_lru.splice(g_lru.end(), g_lru, it->second.lru);  // used now
			return it->second.image;
		}
		// queued already: move it to the front of the line (it is wanted again now)
		if (const auto q = std::find(g_queue.begin(), g_queue.end(), key); q != g_queue.end()) {
			if (q + 1 != g_queue.end()) {
				g_queue.erase(q);
				g_queue.push_back(std::move(key));
			}
			return nullptr;
		}
		g_queue.push_back(std::move(key));
		if (g_queue.size() > 512) g_queue.pop_front();  // requests nobody looks at any more
		if (!g_worker) {
			g_worker = true;
			std::thread(Worker).detach();
		}
		g_wake.notify_one();
		return nullptr;
	}

	unsigned Seq() { return g_seq.load(); }

	void Forget(const std::wstring& a_path)
	{
		std::lock_guard lk(g_lock);
		for (auto it = g_cache.begin(); it != g_cache.end();) {
			if (std::get<0>(it->first) == a_path) {
				g_bytes -= Bytes(*it->second.image);
				g_lru.erase(it->second.lru);
				it = g_cache.erase(it);
			} else {
				++it;
			}
		}
		++g_seq;
	}
}
