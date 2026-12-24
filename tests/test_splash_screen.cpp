#include "doctest.h"
#include "TestFsUtil.h"
#include <Application/AppIcon.h>        // hePngWrite
#include <Application/SplashScreen.h>
#include <SDL3/SDL.h>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <string>
#include <thread>
#include <vector>

// The splash of a starting application, without a window: where things go on the
// loading picture (a pure function), when it may go (a class with no clock of its
// own), and what is really painted (into a surface). HE_UI_DUMP_DIR writes the
// painted ones as BMP, to look at.

namespace fs = std::filesystem;

namespace
{
	struct Size { int w, h; };
	constexpr Size kScreens[] = { { 1920, 1080 }, { 3440, 1440 }, { 1024, 768 }, { 3840, 2160 } };   // 16:9, 21:9, 4:3, 4K

	// A picture with something to see in it: a dark sky, a circle in the middle that
	// must stay a circle, and a red frame that a cover crop cuts on two sides.
	fs::path testPicture(const fs::path& dir, int w, int h)
	{
		std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4);
		const float cx = w * 0.5f, cy = h * 0.5f, r = h * 0.3f;
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x)
			{
				std::uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
				const bool  edge = x < w / 40 || x >= w - w / 40;
				const float d    = std::hypot(x - cx, y - cy);
				p[0] = edge ? 200 : (d < r ? 240 : 30);
				p[1] = edge ?  30 : (d < r ? 190 : static_cast<std::uint8_t>(40 + 90 * y / h));
				p[2] = edge ?  30 : (d < r ?  80 : 120);
				p[3] = 255;
			}
		const fs::path file = dir / ("picture_" + std::to_string(w) + ".png");
		REQUIRE(HE::hePngWrite(file, px.data(), w, h));
		return file;
	}

	fs::path scratch()
	{
		const fs::path d = fs::temp_directory_path() / "he_splash_test";
		fs::create_directories(d);
		return d;
	}

	HE::SplashConfig pictureConfig(const fs::path& picture)
	{
		HE::SplashConfig c;
		c.enabled  = true;
		c.style    = HE::SplashStyle::Fullscreen;
		c.title    = "Title that must not be shown";
		c.logoPath = picture.string();
		return c;
	}

	// What is on the splash, read back through the same BMP the dump writes.
	struct Shot
	{
		SDL_Surface* s = nullptr;
		Shot(const HE::SplashScreen& splash, const fs::path& file)
		{
			REQUIRE(splash.saveImage(file.string()));
			SDL_Surface* raw = SDL_LoadBMP(file.string().c_str());
			REQUIRE(raw != nullptr);
			s = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
			SDL_DestroySurface(raw);
			REQUIRE(s != nullptr);
		}
		~Shot() { SDL_DestroySurface(s); }
		const std::uint8_t* at(int x, int y) const
		{ return static_cast<const std::uint8_t*>(s->pixels) + static_cast<size_t>(y) * s->pitch + x * 4; }
	};
}

TEST_CASE("Splash layout: the picture covers every screen shape, centred and in proportion")
{
	for (const Size s : kScreens)
		for (const float density : { 1.0f, 1.5f })
		{
			const HE::SplashLayout l = HE::splashLayout(s.w, s.h, density, 1920, 1080);
			INFO("screen " << s.w << "x" << s.h << " density " << density);
			// The seen part has the screen's shape ...
			CHECK(l.crop.w / l.crop.h == doctest::Approx(static_cast<float>(s.w) / s.h).epsilon(0.001));
			// ... is as large as it can be (one side is the picture's whole side) ...
			CHECK((l.crop.w == doctest::Approx(1920.0f) || l.crop.h == doctest::Approx(1080.0f)));
			CHECK(l.crop.w <= 1920.5f);
			CHECK(l.crop.h <= 1080.5f);
			// ... and cut evenly.
			CHECK(l.crop.x == doctest::Approx((1920.0f - l.crop.w) / 2).epsilon(0.001));
			CHECK(l.crop.y == doctest::Approx((1080.0f - l.crop.h) / 2).epsilon(0.001));
		}
	// 16:9 on 16:9 cuts nothing, 21:9 cuts top and bottom, 4:3 left and right.
	CHECK(HE::splashLayout(1280, 720, 1.0f, 1920, 1080).crop.y == doctest::Approx(0.0f));
	CHECK(HE::splashLayout(3440, 1440, 1.0f, 1920, 1080).crop.y > 100.0f);
	CHECK(HE::splashLayout(1024, 768, 1.0f, 1920, 1080).crop.x > 100.0f);
}

TEST_CASE("Splash layout: bar and text sit at the lower edge, readable at every density")
{
	for (const Size s : kScreens)
		for (const float density : { 1.0f, 1.5f })
		{
			const HE::SplashLayout l = HE::splashLayout(s.w, s.h, density, 0, 0);
			INFO("screen " << s.w << "x" << s.h << " density " << density);
			CHECK(l.bar.y > s.h * 0.9f);
			CHECK(l.bar.y + l.bar.h < s.h);
			CHECK(l.bar.x > 0.0f);
			CHECK(l.bar.x + l.bar.w == doctest::Approx(s.w - l.bar.x));
			CHECK(l.bar.h >= std::floor(3.0f * density));   // slim, but not a hairline
			CHECK(l.bar.h <= s.h * 0.01f);
			CHECK(l.textPx >= 18.0f * density);
			CHECK(l.textPx >= s.h / 27.0f);                 // readable from the sofa as well ...
			CHECK(l.textPx <= std::max(s.h / 25.0f, 19.0f * density));   // ... and still one line in the corner
			CHECK(l.textX == doctest::Approx(l.bar.x));
			CHECK(l.textBaseline < l.bar.y - l.textPx * 0.3f);      // descenders clear the bar
			CHECK(l.textBaseline - l.textPx > s.h * 0.8f);
		}
	// The same screen at a higher density: larger text, thicker bar.
	const HE::SplashLayout one = HE::splashLayout(640, 360, 1.0f, 0, 0), more = HE::splashLayout(640, 360, 1.5f, 0, 0);
	CHECK(more.textPx > one.textPx);
	CHECK(more.bar.h > one.bar.h);
	// Nonsense in, something drawable out.
	const HE::SplashLayout none = HE::splashLayout(0, -5, 0.0f, 0, 0);
	CHECK(std::isfinite(none.bar.w));
	CHECK(none.bar.h > 0.0f);
}

TEST_CASE("Splash life: not before the first frame, and not after one slow one")
{
	HE::SplashLife life(/*untilCalm=*/true);
	CHECK_FALSE(life.done(0.0));
	CHECK_FALSE(life.done(500.0));                 // no frame, no end: the renderer may take minutes
	life.framePresented(10.0, 2.9, false);         // the first frame, pipelines and all
	CHECK_FALSE(life.done(10.0));
	life.framePresented(13.2, 3.2, false);         // the second is as slow
	CHECK_FALSE(life.done(13.2));
	life.framePresented(13.3, 0.016, false);
	CHECK_FALSE(life.done(13.3));                  // one quick frame may be luck
	life.framePresented(13.4, 0.016, true);        // quick because its assets are still on the way
	CHECK_FALSE(life.done(13.4));
	life.framePresented(13.5, 0.016, false);
	life.framePresented(13.6, 0.016, false);
	CHECK(life.done(13.6));
	CHECK(std::string(life.reason()).find("quick") != std::string::npos);
}

TEST_CASE("Splash life: the panel goes with the first presented frame")
{
	HE::SplashLife life;
	CHECK_FALSE(life.done(3.0));
	life.framePresented(5.0, 2.0, true);
	CHECK(life.done(5.0));
}

TEST_CASE("Splash life: a machine that never gets quick is shown its game anyway")
{
	HE::SplashLife life(true);
	double now = 0.0;
	int    frames = 0;
	while (!life.done(now) && frames < 1000) { now += 1.0; life.framePresented(now, 1.0, false); ++frames; }
	CHECK(frames == 11);                           // ten seconds after the first one
	HE::SplashLife worst(true);                    // half a minute a frame
	worst.framePresented(30.0, 30.0, false);
	worst.framePresented(60.0, 30.0, false);
	CHECK_FALSE(worst.done(60.0));
	worst.framePresented(90.0, 30.0, false);
	CHECK(worst.done(90.0));
}

TEST_CASE("Splash life: held by the game, released, and never longer than the limit")
{
	const auto ready = [](HE::SplashLife& l, double at) {
		l.framePresented(at, 0.016, false);
		l.framePresented(at + 0.02, 0.016, false); };

	HE::SplashLife released(true);
	released.hold(true);
	ready(released, 5.0);
	CHECK_FALSE(released.done(5.1));
	CHECK_FALSE(released.done(5.1 + 30.0));
	released.hold(false);
	CHECK(released.done(5.1 + 30.0));

	HE::SplashLife forgotten(true);
	forgotten.hold(true);
	ready(forgotten, 100.0);
	CHECK_FALSE(forgotten.done(100.1));            // the minute starts here, not at the start of the process
	CHECK_FALSE(forgotten.done(100.1 + HE::SplashLife::kHoldLimitSeconds - 0.1));
	CHECK(forgotten.done(100.1 + HE::SplashLife::kHoldLimitSeconds));
	CHECK(std::string(forgotten.reason()).find("held too long") != std::string::npos);

	HE::SplashLife let(true);                      // held and let go before it mattered
	let.hold(true);
	let.hold(false);
	ready(let, 1.0);
	CHECK(let.done(1.1));
}

TEST_CASE("Splash picture: painted over the whole surface, in proportion, with bar and text")
{
	const fs::path dir     = scratch();
	const fs::path picture = testPicture(dir, 2560, 1440);
	const char*    dump    = std::getenv("HE_UI_DUMP_DIR");
	for (const Size s : kScreens)
		for (const float density : { 1.0f, 1.5f })
		{
			INFO("screen " << s.w << "x" << s.h << " density " << density);
			HE::SplashConfig cfg = pictureConfig(picture);
			HE::SplashScreen plain, withText;
			REQUIRE(plain.openOffscreen(cfg, s.w, s.h, density));
			cfg.subtitle = "\xC3\x9C" "ber den Wolken \xE2\x80\x94 Version 0.4";   // Über den Wolken — Version 0.4
			REQUIRE(withText.openOffscreen(cfg, s.w, s.h, density));
			plain.setStatus("A step nobody may read", 0.5f);
			withText.setStatus("Another one", 0.5f);
			CHECK(plain.window() == nullptr);

			const Shot a(plain, dir / "a.bmp"), b(withText, dir / "b.bmp");
			REQUIRE(a.s->w == s.w);
			REQUIRE(a.s->h == s.h);
			const HE::SplashLayout l = HE::splashLayout(s.w, s.h, density, 2560, 1440);

			// Covered to the corners: no black strip at the top, left or right.
			for (const int x : { 0, s.w / 2, s.w - 1 }) CHECK(a.at(x, 0)[2] >= 25);
			// The picture's red frame is there on a 16:9 screen and cut off on 4:3.
			CHECK((a.at(2, s.h / 2)[0] > 150) == (s.w * 3 != s.h * 4));
			// The circle is a circle.
			const auto gold = [&](int x, int y) { return a.at(x, y)[0] > 200 && a.at(x, y)[2] < 140; };
			int across = 0, down = 0;
			for (int x = 0; x < s.w; ++x) across += gold(x, s.h / 2);
			for (int y = 0; y < s.h * 3 / 4; ++y) down += gold(s.w / 2, y);   // the lower part is darkened
			const float radius = across * 0.5f;
			CHECK(down == doctest::Approx(s.h * 3 / 4 - (s.h * 0.5f - radius)).epsilon(0.02));

			// Half the bar is full: white on the left, the track on the right.
			const int by = static_cast<int>(l.bar.y + l.bar.h * 0.5f);
			CHECK(a.at(static_cast<int>(l.bar.x + l.bar.w * 0.25f), by)[1] > 200);
			CHECK(a.at(static_cast<int>(l.bar.x + l.bar.w * 0.75f), by)[1] < 170);

			// Without a subtitle there is no text at all, neither the title nor the step.
			size_t changed = 0, outside = 0;
			for (int y = 0; y < s.h; ++y)
				for (int x = 0; x < s.w; ++x)
					if (std::abs(a.at(x, y)[1] - b.at(x, y)[1]) > 40)
					{
						++changed;
						outside += y < l.textBaseline - l.textPx * 1.2f || y >= l.bar.y;
					}
			CHECK(changed > 200);      // the subtitle is written ...
			CHECK(outside == 0);       // ... and only in its line

			if (dump && *dump)
				CHECK(withText.saveImage((fs::path(dump) / ("loading_" + std::to_string(s.w) + "x" + std::to_string(s.h)
				                          + (density > 1.0f ? "_150" : "_100") + ".bmp")).string()));
		}
	he_test::removeAllQuiet(dir);
}

TEST_CASE("Splash picture: a long line is written smaller in a narrow window, not cut off")
{
	const fs::path dir = scratch();
	const std::string line = "A studio with a rather long name presents its first game, version 1.12.3";
	for (const Size s : { Size{ 1024, 768 }, Size{ 720, 1280 }, Size{ 3840, 2160 } })
	{
		INFO("window " << s.w << "x" << s.h);
		HE::SplashConfig cfg = pictureConfig("no such file.png");   // black: every lit pixel is text or bar
		cfg.subtitle = line + ".";
		HE::SplashScreen dot, wide;
		REQUIRE(dot.openOffscreen(cfg, s.w, s.h, 1.0f));
		cfg.subtitle = line + "M";
		REQUIRE(wide.openOffscreen(cfg, s.w, s.h, 1.0f));
		const Shot a(dot, dir / "dot.bmp"), b(wide, dir / "wide.bmp");
		const HE::SplashLayout l = HE::splashLayout(s.w, s.h, 1.0f, 0, 0);
		size_t last = 0, beyond = 0;
		for (int y = 0; y < static_cast<int>(l.bar.y); ++y)
			for (int x = 0; x < s.w; ++x)
			{
				last   += std::abs(a.at(x, y)[1] - b.at(x, y)[1]) > 40;
				beyond += b.at(x, y)[1] > 40 && x > l.bar.x + l.bar.w + 1.0f;
			}
		CHECK(last > 10);      // its last letter is there to see
		CHECK(beyond == 0);    // and it ends where the bar does
	}
	he_test::removeAllQuiet(dir);
}

TEST_CASE("Splash picture: a picture much larger than the window is averaged, not sampled")
{
	// Lines one pixel wide in a picture four times the window: anything but an average
	// turns them into stripes.
	const fs::path dir = scratch();
	const int w = 2560, h = 1440;
	std::vector<std::uint8_t> px(static_cast<size_t>(w) * h * 4, 255);
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x)
			for (int c = 0; c < 3; ++c) px[(static_cast<size_t>(y) * w + x) * 4 + c] = (x + y) % 2 ? 255 : 0;
	REQUIRE(HE::hePngWrite(dir / "lines.png", px.data(), w, h));

	HE::SplashScreen s;
	REQUIRE(s.openOffscreen(pictureConfig(dir / "lines.png"), 640, 360, 1.0f));
	const Shot shot(s, dir / "lines.bmp");
	int lo = 255, hi = 0;
	for (int y = 0; y < 200; ++y)
		for (int x = 0; x < 640; ++x) { lo = std::min<int>(lo, shot.at(x, y)[1]); hi = std::max<int>(hi, shot.at(x, y)[1]); }
	CHECK(lo > 110);
	CHECK(hi < 145);
	he_test::removeAllQuiet(dir);
}

TEST_CASE("Splash bar: moves with the work that was done, and never back")
{
	HE::SplashConfig cfg = pictureConfig("no such file.png");   // black, and still a splash
	HE::SplashScreen s;
	HE::startupPulse();                             // no splash: nothing happens
	REQUIRE(s.openOffscreen(cfg, 320, 180, 1.0f));
	CHECK(s.isOpen());

	s.setStatus("Renderer", 0.1f, 0.4f);
	CHECK(s.progress() == doctest::Approx(0.1f));
	HE::startupPulse(0.5f);                         // half of this step
	CHECK(s.progress() == doctest::Approx(0.25f));
	HE::startupPulse(0.2f);
	CHECK(s.progress() == doctest::Approx(0.25f));  // a smaller fraction later is not a step back
	float last = s.progress();
	for (int i = 0; i < 500; ++i)                   // more pipelines than anybody counted on
	{
		HE::startupPulse();
		CHECK(s.progress() >= last);
		last = s.progress();
	}
	CHECK(last > 0.39f);
	CHECK(last <= 0.4f);                            // ... stay inside their step

	std::thread([] { HE::startupPulse(1.0f); }).join();
	CHECK(s.progress() == doctest::Approx(last));   // another thread's work is not painted

	s.setStatus("Next", 0.2f);
	CHECK(s.progress() == doctest::Approx(last));

	// The game's own loading takes the bar over from where it is.
	s.setGameProgress(0.0f);
	const float from = s.progress();
	s.setStatus("Engine step", 0.9f, 1.0f);
	HE::startupPulse();
	CHECK(s.progress() == doctest::Approx(from));
	s.setGameProgress(0.5f);
	CHECK(s.progress() == doctest::Approx(from + (1.0f - from) * 0.5f));
	s.setGameProgress(0.1f);
	s.setGameProgress(std::numeric_limits<float>::quiet_NaN());
	CHECK(s.progress() == doctest::Approx(from + (1.0f - from) * 0.5f));
	s.setGameProgress(7.0f);
	CHECK(s.progress() == doctest::Approx(1.0f));

	s.close();
	CHECK_FALSE(s.isOpen());
	s.close();                                      // twice is once
	HE::startupPulse();
	s.setStatus("Too late", 1.0f);
	CHECK(s.progress() == doctest::Approx(0.0f));
	CHECK_FALSE(s.saveImage("nowhere.bmp"));
}

TEST_CASE("Splash panel: still the branded panel, painted without a window too")
{
	HE::SplashConfig cfg;
	cfg.enabled  = true;
	cfg.title    = "Some Editor";
	cfg.subtitle = "1.2.3";
	HE::SplashScreen s;
	CHECK_FALSE(HE::SplashScreen::wanted(HE::SplashConfig{}));   // off unless a host asks for it
	REQUIRE(s.openOffscreen(cfg, 780, 402, 1.5f));
	s.setStatus("Loading icons", 0.6f);
	const fs::path dir = scratch();
	const Shot shot(s, dir / "panel.bmp");
	CHECK(shot.at(390, 1)[0] > 180);                // the gold rule along the top
	CHECK(shot.at(200, 402 - 41)[0] > 180);         // the bar, filled this far
	if (const char* dump = std::getenv("HE_UI_DUMP_DIR"); dump && *dump)
		CHECK(s.saveImage((fs::path(dump) / "loading_panel.bmp").string()));
	he_test::removeAllQuiet(dir);
}
