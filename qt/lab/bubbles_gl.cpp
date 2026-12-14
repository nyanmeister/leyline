// A disposable Leyline window, using the real sidebar and no user graph.
// Linux only: both the engine and Qt resolve their state from the XDG paths.
#include "backdrop.h"
#include "engine.h"
#include "settings.h"
#include "theme.h"
#include "window.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QShortcut>
#include <QStyle>
#include <QTemporaryDir>
#include <QTimer>
#include <QVector2D>
#include <QVector3D>
#include <cstdio>
#include <ctime>
#include <memory>
#include <vector>

namespace {
struct Lens {
	float x, y, radius, softness, phase, age, rise;
};

// The same layer order, seeds and centres as bubbles.rs. Instance zero is
// the full-size water plane. Only time and viewport change while playing.
std::vector<Lens> scene(bool night) {
	std::vector<Lens> lenses(1);
	quint32 seed = night ? 121 : 628;
	auto random = [&] {
		seed = seed * 1664525u + 1013904223u;
		return float(seed >> 8) / 16777216.f;
	};
	auto school = [&](int count, float size, float softness, bool rising) {
		for (int i = 0; i < count; ++i) {
			float phase = 6.2831853f * random();
			float r = size * (0.28f + 0.72f * random());
			float x = 500 * random(), y = 1500 * random();
			if (rising) y = y * 1.25f - 187.5f;
			lenses.push_back({x, y, r, softness, phase, rising ? random() : 0.f,
			                  rising ? 230 + 440 * random() : 0.f});
		}
	};
	school(29, 85, 0.11f, false);
	school(164, 7, 0.05f, true);
	school(66, 23, 0.004f, true);
	const float near[][3] = {
		{57,53,24}, {169,78,31}, {413,104,42}, {79,202,55}, {308,337,164}, {174,445,57},
		{75,554,64}, {430,581,43}, {228,659,42}, {394,764,85}, {97,820,57}, {308,931,37},
		{103,1037,81}, {394,1100,68}, {62,1190,33}, {230,1217,48}, {356,1327,82}, {85,1420,75}
	};
	for (auto [x, y, r] : near)
		lenses.push_back({x, y, r, 0, (x + y) * 0.054f, 0, 0});
	return lenses;
}

class Glass final : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core {
public:
	Glass(QWidget *sidebar, bool night, QColor ground, int wash, bool bench)
	    : QOpenGLWidget(sidebar), night_(night), ground_(ground), wash_(wash), bench_(bench) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		setFocusPolicy(Qt::NoFocus);
		setGeometry(sidebar->rect());
		sidebar->installEventFilter(this);
		lower();
		tick_.setTimerType(Qt::PreciseTimer);
		tick_.setSingleShot(true);
		connect(&tick_, &QTimer::timeout, this, [this] {
			update();
			schedule();
		});
		connect(qApp, &QGuiApplication::applicationStateChanged, this, [this] { pace(); });
		connect(this, &QOpenGLWidget::frameSwapped, this, [this] { ++swaps; });
	}
	~Glass() override {
		if (context()) cleanup();
	}
	int swaps = 0;
	bool ready() const { return program_ && program_->isLinked() && vao_; }
	void pause() { paused_ = true; pace(); }
	void present(bool enabled, const Settings &settings) {
		wash_ = settings.textWash;
		unfocused_ = settings.artUnfocused;
		setVisible(enabled);
		pace();
		if (enabled) update();
	}

protected:
	bool eventFilter(QObject *target, QEvent *event) override {
		if (target == parentWidget() && event->type() == QEvent::Resize)
			setGeometry(parentWidget()->rect());
		return false;
	}
	void showEvent(QShowEvent *e) override { QOpenGLWidget::showEvent(e); pace(); }
	void hideEvent(QHideEvent *e) override { QOpenGLWidget::hideEvent(e); stop(); }

	void initializeGL() override {
		if (!initializeOpenGLFunctions()) return;
		connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &Glass::cleanup, Qt::DirectConnection);
		std::fprintf(stderr, "Renderer: %s\n", glGetString(GL_RENDERER));
		program_ = std::make_unique<QOpenGLShaderProgram>();
		if (!program_->addShaderFromSourceFile(QOpenGLShader::Vertex, ":/lab/bubbles.vert") ||
		    !program_->addShaderFromSourceFile(QOpenGLShader::Fragment, ":/lab/bubbles.frag") ||
		    !program_->link()) return;
		const auto lenses = scene(night_);
		count_ = int(lenses.size());
		glGenVertexArrays(1, &vao_);
		glBindVertexArray(vao_);
		glGenBuffers(1, &buffer_);
		glBindBuffer(GL_ARRAY_BUFFER, buffer_);
		glBufferData(GL_ARRAY_BUFFER, count_ * sizeof(Lens), lenses.data(), GL_STATIC_DRAW);
		glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(Lens), nullptr);
		glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(Lens),
		                      reinterpret_cast<void *>(offsetof(Lens, phase)));
		for (int i : {0, 1}) {
			glEnableVertexAttribArray(i);
			glVertexAttribDivisor(i, 1);
		}
		glBindVertexArray(0);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	}
	void paintGL() override {
		if (!ready()) return;
		const float scale = 500.f / qMax(width(), 250);
		program_->bind();
		program_->setUniformValue("extent", QVector2D(width() * scale, height() * scale));
		program_->setUniformValue("phase", float(elapsed() % 12000000000LL) / 12000000000.f);
		program_->setUniformValue("night", int(night_));
		program_->setUniformValue("ground", QVector3D(ground_.redF(), ground_.greenF(), ground_.blueF()));
		program_->setUniformValue("wash", wash_ / 100.f);
		glDisable(GL_DEPTH_TEST);
		glEnable(GL_BLEND);
		glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
		glBindVertexArray(vao_);
		glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count_);
		glBindVertexArray(0);
		program_->release();
	}
private:
	void cleanup() {
		disconnect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &Glass::cleanup);
		makeCurrent();
		program_.reset();
		if (buffer_) glDeleteBuffers(1, &buffer_);
		if (vao_) glDeleteVertexArrays(1, &vao_);
		buffer_ = vao_ = 0;
		doneCurrent();
	}
	qint64 elapsed() const { return held_ + (clock_.isValid() ? clock_.nsecsElapsed() : 0); }
	void stop() {
		held_ = elapsed();
		clock_.invalidate();
		tick_.stop();
	}
	void pace() {
		const bool run = !paused_ && Sidebar::canAnimate(this, bench_ || unfocused_);
		if (run == clock_.isValid()) return;
		if (run) {
			clock_.start();
			schedule();
		} else stop();
	}
	void schedule() {
		// Absolute deadlines skip missed frames and never add shader or swap
		// time to the period. Pauses preserve the last phase.
		constexpr qint64 step = 1000000000LL / 60;
		tick_.start(int((step - elapsed() % step + 999999) / 1000000));
	}
	bool night_;
	QColor ground_;
	int wash_;
	bool bench_, paused_ = false, unfocused_ = false;
	QTimer tick_;
	QElapsedTimer clock_;
	qint64 held_ = 0;
	std::unique_ptr<QOpenGLShaderProgram> program_;
	GLuint vao_ = 0, buffer_ = 0;
	int count_ = 0;
};
} // namespace

int main(int argc, char **argv) {
	if (argc == 2 && QByteArray(argv[1]) == "--version") {
		std::puts("leyline-bubbles-lab 0.1.1");
		return 0;
	}
	QString root = qEnvironmentVariable("XDG_DATA_HOME");
	if (!QDir::isAbsolutePath(root)) root = QDir::homePath() + "/.local/share";
	QTemporaryDir temp;
	if (!temp.isValid()) return 1;
	for (const char *key : {"XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_CACHE_HOME"})
		qputenv(key, temp.filePath(key).toUtf8());
	QApplication app(argc, argv);
	QCommandLineParser args;
	args.addHelpOption();
	args.addOption({"day", "Use Aero instead of Aero Dark."});
	args.addOption({"cpu", "Play the installed APNG with the normal sidebar."});
	args.addOption({"bench", "Run a non-activating, offscreen X11 timing probe."});
	args.addOption({"capture", "Save the OpenGL layer as PNG.", "file"});
	args.process(app);
	const bool night = !args.isSet("day"), bench = args.isSet("bench");
	if (bench && (app.platformName() != "xcb" || args.isSet("cpu"))) {
		std::fprintf(stderr, "--bench needs X11 and the GPU path\n");
		return 2;
	}
	Settings settings;
	settings.theme = night ? "aero-dark" : "aero";
	settings.backdrop = "bubbles";
	settings.textWash = 60;
	qunsetenv("LEYLINE_SIDEBAR_ART");
	bool gpu = !args.isSet("cpu") && app.platformName() != "offscreen" && app.platformName() != "minimal";
	QSurfaceFormat format;
	format.setVersion(3, 3);
	format.setProfile(QSurfaceFormat::CoreProfile);
	if (gpu) {
		QOpenGLContext probe;
		probe.setFormat(format);
		gpu = probe.create() && !probe.isOpenGLES() && probe.format().version() >= qMakePair(3, 3);
	}
	settings.artMoves = !gpu;
	applyTheme(settings.theme, app.palette(), app.style()->name());
	// Only replace Bubbles in the disposable profile. A global art override
	// would make every choice in Options play the same animation.
	const QString folder = "/leyline/themes/" + settings.theme;
	const QString local = root + folder;
	const QString art = local + (QFile::exists(local + "/bubbles-motion.png") ? "/bubbles-motion.png" : "/bubbles.png");
	const QString copy = temp.filePath("XDG_DATA_HOME") + folder + "/bubbles.png";
	if (QFile::exists(art) && QFile::exists(copy)) {
		if (!QFile::rename(copy, temp.filePath("original.png")) || !QFile::copy(art, copy)) {
			std::fprintf(stderr, "Cannot copy Bubbles into the temporary theme\n");
			return 1;
		}
	}
	const Theme theme = themeFromPalette();
	const QString graph = temp.filePath("Tide Pool");
	if (!QDir().mkpath(graph + "/pages")) return 1;
	for (const QString &page : {"Sunlight", "Bubble rings", "Sea glass", "Blue hour", "Reflections", "Ocean currents"}) {
		QFile file(graph + "/pages/" + page + ".md");
		if (!file.open(QIODevice::WriteOnly) || file.write("- ## Under the surface\n  - Sunlight filters through the water.\n  - [[Bubble rings]] rise past [[Sea glass]].\n- ## Field notes\n  - Follow a single reflection as it crosses the light.\n") < 0) return 1;
	}
	Engine engine;
	QString error;
	if (!engine.open(graph, &error)) {
		std::fprintf(stderr, "Opening temporary notebook: %s\n", qPrintable(error));
		return 1;
	}
	Window window(engine, theme, settings);
	window.resize(1100, 858);
	window.go({Location::PageView, "pages/Sunlight.md", {}});
	window.setWindowTitle("Leyline · Bubbles lab · temporary notebook");
	if (bench) {
		window.setWindowFlags(Qt::BypassWindowManagerHint | Qt::WindowDoesNotAcceptFocus);
		window.setAttribute(Qt::WA_ShowWithoutActivating);
		window.move(-6000, -6000);
	}
	auto *sidebar = dynamic_cast<Sidebar *>(window.findChild<QWidget *>("pageSidebar"));
	if (!sidebar) return 1;
	Glass *glass = nullptr;
	if (gpu) {
		glass = new Glass(sidebar, night, theme.surface, settings.textWash, bench);
		glass->setFormat(format);
	}
	window.show();
	if (glass && !glass->ready()) {
		delete glass;
		glass = nullptr;
		settings.artMoves = true;
		window.applySettings(settings);
	}
	if (!glass) {
		std::fprintf(stderr, "Fallback: %s\n", sidebar->frame() >= 0 ? "APNG" : "still");
	} else {
		auto title = [&] {
			const QString mode = glass->isHidden() ? (sidebar->frame() >= 0 ? "APNG" : "Still") : "GPU";
			const QString text = "Bubbles lab · " + mode + " · F6 to compare · temporary notebook";
			if (window.windowTitle() == text) return;
			window.setWindowTitle(text);
			std::fprintf(stderr, "Showing %s\n", qPrintable(mode));
		};
		auto render = [&, title](const Settings &current) {
			const bool useGpu = gpu && current.artMoves && current.backdrop == "bubbles";
			glass->present(useGpu, current);
			// The ordinary player gets its new picture after this callback.
			QTimer::singleShot(0, &window, title);
			return useGpu;
		};
		window.setBackdropRenderer(render);
		settings.artMoves = true;
		window.applySettings(settings);
		auto *swap = new QShortcut(QKeySequence(Qt::Key_F6), &window);
		QObject::connect(swap, &QShortcut::activated, &window, [&, render] {
			gpu = !gpu;
			window.setBackdropRenderer(render);
		});
	}
	if (args.isSet("capture") && glass) {
		QTimer::singleShot(500, glass, [glass, path = args.value("capture")] {
			if (!glass->grabFramebuffer().save(path)) std::fprintf(stderr, "Capture failed\n");
		});
	}
	if (bench) {
		if (!glass) return 2;
		QTimer::singleShot(2000, glass, [glass] {
			auto sample = [glass](int ms, bool active) {
				const auto cpu = std::clock();
				const int before = glass->swaps;
				QElapsedTimer timer;
				timer.start();
				QTimer::singleShot(ms, glass, [=] {
					const double seconds = timer.nsecsElapsed() * 1e-9;
					std::fprintf(stderr, "%s %.1f swaps/s, %.1f%% CPU over %.2fs\n",
					             active ? "moving" : "paused", (glass->swaps - before) / seconds,
					             100. * (std::clock() - cpu) / CLOCKS_PER_SEC / seconds, seconds);
					if (active) glass->pause();
					else qApp->quit();
				});
			};
			sample(5000, true);
			QTimer::singleShot(5500, glass, [sample] { sample(3000, false); });
		});
	}
	return app.exec();
}
