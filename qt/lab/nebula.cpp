// Render in sidebar coordinates. Each motion is periodic in one turn of t.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
using namespace std;
constexpr int W = 250, H = 800, S = 2;
constexpr double tau = 6.283185307179586;
struct RGB {
	double r, g, b;
	RGB operator+(RGB v) const { return {r + v.r, g + v.g, b + v.b}; }
	RGB operator*(double k) const { return {r * k, g * k, b * k}; }
};
double sq(double x) { return x * x; }
double sat(double x) { return clamp(x, 0., 1.); }
double s(double x) {
	x = sat(x);
	return x * x * (3 - 2 * x);
}
double bell(double x) { return exp(-x * x); }
double mix(double a, double b, double t) { return a + (b - a) * t; }
double grid[512][512];
double noise(double x, double y) {
	int i = int(floor(x)), j = int(floor(y));
	double u = s(x - i), v = s(y - j);
	auto a = grid[j & 511], b = grid[(j + 1) & 511];
	return mix(mix(a[i & 511], a[(i + 1) & 511], u), mix(b[i & 511], b[(i + 1) & 511], u), v);
}
double fb(double x, double y, int n = 7, double fall = .56) {
	double z = 0, k = 1;
	for (int i = 0; i < n; i++) {
		z += noise(x, y) * k;
		double a = x * 1.63 + y * 1.24 + 41.3;
		y = y * 1.63 - x * 1.24 + 17.8;
		x = a;
		k *= fall;
	}
	return z;
}
struct Gas {
	double x, y, X, Y, a, b, f, d, light;
	Gas(double x, double y) : x(x), y(y) {
		a = fb(x / 91 + 5, y / 91);
		b = fb(x / 84 + 23, y / 84 + 7);
		X = x + 18 * a;
		Y = y + 20 * b;
		f = fb(X / 44, Y / 44, 7, .62);
		d = fb(X / 19 + 70, Y / 19 + 1, 6, .59);
		light = exp(.6 * f + .3 * d);
	}
	RGB cinder(double t) const {
		// Light washes up the ionisation front behind three pillars of dust.
		double u = X - .61 * (153 - Y);
		double pillar = min({hypot((u - 131) * 1.5, min(0., Y - 113) * 1.3) - 28,
		                     hypot((u - 68) * 1.6, min(0., Y - 158) * 1.2) - 34,
		                     hypot((u - 188) * 2.1, min(0., Y - 194)) - 32});
		double z = min(pillar, .86 * X + .48 * (315 - Y) - 122) + 7 * f + 3 * d;
		double beam = bell((x - 184) / 117) * bell((y - 133) / 116);
		double heat = .72 + .38 * sin(t + .032 * Y + .014 * X) + .21 * sin(t * 2 - .07 * Y + .45 * f);
		double rim = bell((z - 3) / 4) + .61 * bell((z - 6) / 15) + .31 * bell((z - 10) / 33);
		double fire = (rim * (.55 + beam * 1.5) * (.68 + .45 * light) * heat);
		double lit = s((z + 6) / 30);
		double far = bell((X - 141 + 80 * sin(Y / 83)) / 60) * light;
		RGB c = RGB{6, 7, 15} + RGB{27, 66, 89} * ((beam + .25) * lit * (.65 + .38 * light)) +
		        RGB{82, 30, 19} * (far * .66) + RGB{9, 12, 23} * (light * .38);
		c = c + RGB{244, 86, 19} * fire + RGB{52, 54, 33} * (fire * fire * .65) +
		    RGB{121, 144, 157} * (bell((x - 185) / 52) * bell((y - 103) / 50) * lit * (heat + .15));
		return c;
	}
	RGB iris(double t) const {
		double i = x - 165 + 5 * a, j = y - 139 + 6 * b;
		double U = (.86 * i - .51 * j) / 86, V = (.51 * i + .86 * j) / 61;
		double rad = hypot(U, V), angle = atan2(V, U);
		double r = rad + .05 * f + .035 * d + .034 * sin(5 * angle + .4 * f);
		double ray = fb(cos(angle) * 26, sin(angle) * 26 + .7 * r, 5);
		double wave = sin(t * 2 - 11 * r + angle + .32 * f);
		double out = bell((r - 1.12) / .29) * (.82 + .35 * wave);
		double in = bell((r - .89) / .22) * (.82 + .33 * sin(t * 2 - 10 * r + angle + 1));
		double lace = bell((r - 1.08 + .045 * wave) / .042) + .6 * bell((r - 1.22 + .035 * wave) / .036);
		double sparkle = (.55 + .53 * light) * exp(.35 * ray);
		double pool = bell((X - 120 - 74 * sin(Y / 72)) / 75) * light;
		return RGB{4, 8, 19} + RGB{26, 46, 105} * (pool * .63) +
		       RGB{41, 117, 155} * (bell(r / .74) * (.78 + .24 * wave + .3 * ray)) +
		       RGB{4, 190, 172} * ((in + .55 * lace) * sparkle) +
		       RGB{62, 121, 125} * (bell((r - .91 + .06 * wave) / .055) * sparkle) +
		       RGB{208, 54, 25} * ((out + .53 * lace) * sparkle) +
		       RGB{113, 47, 42} * (light * bell((r - 1.36) / .53) * (.68 + .28 * sin(t + r * 9))) +
		       RGB{32, 74, 93} * (bell((Y - 476 + .46 * X) / 56) * light);
	}
	RGB veil(double t) const {
		// Several folded curtains, each carrying a travelling crest of light.
		double u = X - 131 - 93 * sin(Y / 69 - .65);
		double band = .53 * X + Y - 236;
		double drift = sin(t + .018 * X + .031 * Y + .5 * a);
		double v = band + 14 * f + 7 * d + 9 * drift;
		double along = .7 + .39 * sin(2 * t - .039 * X + .023 * Y + .42 * f);
		double hot = bell(v / 18) + .67 * bell((v + 16) / 44);
		double cloud = light * bell(u / 76);
		double wisp = bell((v + 1) / 3) + .44 * bell((v - 10) / 5) + .4 * bell((v + 28) / 8);
		double dust = 1 - .88 * bell((v - 34 + 10 * f) / 15);
		double shine = hot * (.62 + .46 * light) * along;
		double lower = bell((u + 19 * f + 26) / 19) * (.8 + .37 * sin(t - .024 * Y + f));
		return RGB{6, 4, 18} + RGB{48, 21, 112} * (light * .34 + cloud * .78) +
		       (RGB{51, 61, 176} * (light * bell((band + 48) / 59)) +
		        RGB{170, 19, 106} * (cloud * .45 + hot * light * .69 + lower * light) +
		        RGB{107, 26, 72} * (wisp * (along + .3)) + RGB{100, 58, 134} * shine +
		        RGB{85, 95, 138} * (sq(shine) * .23)) *
		           dust;
	}
};
struct Star {
	double x, y, flux, width, phase;
	RGB tint;
};
vector<Star> stars;
enum class Scene { Cinder = 66, Nebula, Veil };
void init(Scene scene) {
	mt19937 rng(4721 + static_cast<int>(scene));
	auto unit = [&] { return rng() / 4294967296.; };
	for (auto &row : grid)
		for (double &v : row)
			v = unit() * 2 - 1;
	for (int n = 0; n < 2150; n++) {
		double x = unit() * W, y = unit() * H, p = unit(), h = unit();
		stars.push_back({x, y, .09 + 1.55 * pow(p, 8), .24 + .34 * p, unit() * tau,
		                 h > .78   ? RGB{251, 179, 113}
		                 : h > .36 ? RGB{148, 187, 255}
		                           : RGB{229, 232, 255}});
	}
	auto sun = [&](double x, double y, double w, RGB color) {
		stars.push_back({x, y, 2.8, w, unit() * tau, color});
	};
	if (scene == Scene::Cinder) {
		sun(185, 102, 1.6, {255, 225, 165});
		sun(216, 155, 1., {157, 219, 255});
		sun(98, 366, 1.5, {255, 172, 98});
	}
	if (scene == Scene::Nebula) {
		sun(165, 139, 1.55, {255, 230, 184});
		sun(90, 100, .94, {164, 203, 255});
		sun(188, 388, 1.45, {154, 220, 255});
	}
	if (scene == Scene::Veil) {
		sun(179, 134, 2.05, {205, 216, 255});
		sun(202, 103, 1.05, {255, 177, 210});
		sun(133, 172, .96, {157, 219, 255});
		sun(160, 372, 1.6, {176, 190, 255});
	}
}
void sparkle(vector<RGB> &pixels, int rows, double t) {
	for (auto [cx, cy, flux, w, phase, tint] : stars) {
		bool big = w > .9;
		double twinkle = 1 + .34 * sin(t * 2 + phase) + .18 * sin(t * 3 - phase * 3);
		int R = big ? 43 : flux > .64 ? 5 : 2;
		for (int j = max(0, int((cy - R) * S)); j < min(rows * S, int((cy + R) * S)); j++)
			for (int i = max(0, int((cx - R) * S)); i < min(W * S, int((cx + R) * S)); i++) {
				double x = ((i + .5) / S - cx) / w, y = ((j + .5) / S - cy) / w, r = x * x + y * y;
				double q = exp(-r) + .08 * exp(-r * .14);
				if (big)
					q += .24 * exp(-sqrt(r) * .32) + .33 * (bell(x * 4) + bell(y * 4)) * exp(-sqrt(r) * .14) +
					     .052 * exp(-r * .009);
				RGB &c = pixels[j * W * S + i];
				c = c + tint * (flux * twinkle * q);
			}
	}
}

constexpr int frames = 180;
constexpr int fade = 165;
constexpr int moving = H - fade;

// Bake the dust field once. Only the light travelling through it changes.
using Pixel = std::array<unsigned char, 4>;
vector<Pixel> render(const vector<Gas> &field, Scene scene, double t, int rows) {
	vector<RGB> pixels(W * S * rows * S);
	for (int i = 0; i < W * S * rows * S; ++i) {
		const auto &g = field[i];
		pixels[i] = scene == Scene::Cinder ? g.cinder(t) : scene == Scene::Nebula ? g.iris(t) : g.veil(t);
	}
	sparkle(pixels, rows, t);
	vector<Pixel> out(W * rows);
	auto film = [](double v) { return static_cast<unsigned char>(255 * (1 - exp(-max(0., v) / 227)) + .5); };
	for (int j = 0; j < rows; j++)
		for (int i = 0; i < W; i++) {
			RGB c{};
			for (int dy = 0; dy < S; dy++)
				for (int dx = 0; dx < S; dx++)
					c = c + pixels[(j * S + dy) * W * S + i * S + dx] * (1. / (S * S));
			out[j * W + i] = {film(c.r), film(c.g), film(c.b),
			                  static_cast<unsigned char>(255 * s(double(H - j) / fade) + .5)};
		}
	return out;
}

int main(int argc, char **argv) {
	if (argc == 2 && !strcmp(argv[1], "--version")) {
		puts("leyline-nebula 1.0.0");
		return 0;
	}
	Scene scene;
	if (argc == 2 && !strcmp(argv[1], "cinder"))
		scene = Scene::Cinder;
	else if (argc == 2 && !strcmp(argv[1], "nebula"))
		scene = Scene::Nebula;
	else if (argc == 2 && !strcmp(argv[1], "veil"))
		scene = Scene::Veil;
	else {
		fputs("usage: leyline-nebula cinder|nebula|veil > frames.rgba\n", stderr);
		return 2;
	}
	init(scene);
	vector<Gas> field;
	field.reserve(W * H * S * S);
	for (int j = 0; j < H * S; j++)
		for (int i = 0; i < W * S; i++)
			field.emplace_back((i + .5) / S, (j + .5) / S);

	// A change in the translucent tail would force ffmpeg to replace the whole
	// rectangle. Leave it still and refresh the dimmer list area every third
	// frame. Start just before the loop so the first few steps have history.
	auto previous = render(field, scene, 0, H);
#pragma omp parallel for ordered schedule(dynamic)
	for (int n = -9; n < frames; ++n) {
		int rows = n % 3 == 0 ? moving : 270;
		auto image = render(field, scene, tau * n / frames, rows);
#pragma omp ordered
		{
			// Compare with the last colour actually sent, so even very slow
			// gradients eventually cross the threshold and move.
			for (size_t i = 0; i < image.size(); ++i) {
				auto &p = previous[i];
				auto q = image[i];
				if (abs(p[0] - q[0]) >= 5 || abs(p[1] - q[1]) >= 5 || abs(p[2] - q[2]) >= 5)
					p = q;
			}
			if (n >= 0 &&
			    fwrite(previous.data(), sizeof(Pixel), previous.size(), stdout) != previous.size()) {
				perror("write frame");
				exit(1);
			}
		}
	}
	return fflush(stdout) == 0 ? 0 : 1;
}
