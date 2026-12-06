// dui by Zac Walker, built on libdesktop's four-library application layer
//
// Runs the emulator in a ui::shell, which brings the window, the menu bar, the
// keys and the loop that steps the machine a frame at a time - by the audio
// stream's clock while the sound is on. The screen is a surface element. The
// emulator itself never sees a window, and nothing here names an operating
// system.

#include "libdesktop/core.h"
#include "libdesktop/platform.h"
#include "libdesktop/platform/test_support.h"
#include "libdesktop/render.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/shell.h"
#include "libdesktop/ui/test_support.h"

// The host's handles stay in its implementation, shared with the CLI.
#include "folder-host.h"

#include "debug.h"
#include "machine.h"
#include "sound.h"

#include <algorithm>
#include <array>
#include <deque>
#include <format>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace
{
	constexpr int frames_per_second = 60;
	constexpr int audio_blocks = 4;
	constexpr int samples_per_frame = sound_sample_rate / frames_per_second;

	std::unique_ptr<machine> g_emulator;
	std::unique_ptr<folder_host> g_host;
	platform::audio_stream_ptr g_audio;
	std::array<int16_t, samples_per_frame> g_audio_block = {};

	bool g_sound_on = true;

	// What the machine has been told is held down. A key let go while another
	// window has the focus - a dialog, a shortcut such as Ctrl+O, or another
	// application - is released there, so without this it would stay down in
	// the machine and turn every later key into Ctrl+key.
	std::array<bool, 256> g_keys_down = {};

	// The content area the picture was last composed for.
	core::sizei g_client;

	// The picture sits in the content element below the drawn menu bar, at a
	// whole-number scale. A fractional factor has to drop or double individual
	// rows of pixels, which is what makes an emulated screen look uneven.
	// Each axis gets its own factor, bounded so a pixel is at least square and
	// at most twice as tall as it is wide - roughly its shape on the display a
	// 200-line mode was written for.
	struct picture_layout
	{
		int x = 0, y = 0;
		int scale_x = 1, scale_y = 1;
		int width = 0, height = 0;

		bool operator==(const picture_layout&) const = default;
	};

	picture_layout g_layout;

	// What shows of the scaled screen. The content's surface element keeps it in
	// a texture that each frame updates in place, so a paused or uncovered window
	// is drawn from the same complete frame.
	core::surface_ptr g_picture;

	bool g_headless = false;
	std::string g_target;
	std::string g_root;
	// Source column for each visible destination column, so scaling costs no
	// divide per pixel.
	std::vector<int> g_columns;

	picture_layout compute_layout(core::sizei client);
	bool compose(core::sizei client);
	void release_key(machine_key key);
	void release_all_keys();
	void report(std::string_view message);

	class dui_app final : public ui::shell
	{
	public:
		dui_app() : shell(make_options()) {}

		bool parse_command_line(std::string_view command_line) override;
		void system_event(platform::os_event_type event) override;

		std::vector<ui::command_ptr> make_menus() override { return build_menus(); }
		ui::element_ptr make_content() override;
		bool start(std::string_view command_line) override;
		int main_loop() override;
		void step(double seconds) override;
		void present() override;
		bool key(platform::key key, platform::key_state keys) override;
		bool key_up(platform::key key, platform::key_state keys) override;
		void stop() override;

		void on_window_paint(render::draw_context& dc) override;
		bool on_event(const ui::frame_event& e) override;

		platform::drop_effect drag_over(const platform::clipboard_data& data, platform::key_state keys,
		                                core::pointi loc) override;
		platform::drop_effect drag_drop(platform::clipboard_data& data, platform::key_state keys,
		                                core::pointi loc) override;

		core::mcp::server_info agent_info() override;
		std::vector<std::pair<std::string, std::string>> agent_help() override;
		std::vector<ui::agent_command> agent_commands() override;
		std::string agent_view(core::json::writer& json, size_t listed) override;

	private:
		struct queued_key
		{
			machine_key key = machine_key::none;
			bool down = false;
			bool step_frame = false;
		};

		struct queued_mouse_event
		{
			int frames_wait = 0;
			int x = -1;
			int y = -1;
			int button = -1;
			bool down = false;
		};

		static ui::shell_options make_options();
		static machine_key translate_key(platform::key key);
		static std::vector<std::string> command_line_args(std::string_view command_line);
		static std::string read_text_screen();
		core::mcp::tool_result view_result(std::optional<bool> matched = std::nullopt);
		void clear_agent_queues();
		void pump_agent_queues();
		void add_agent_tools(ui::agent_host& host);
		bool screen_point(core::pointi loc, int& x, int& y) const;
		int run_offscreen();
		// The content, which is the screen: there from init, which makes it, until final_exit, which lets it go.
		ui::surface_element& screen() const { return static_cast<ui::surface_element&>(*content()); }

		// What the menus, a drop and an agent's tool do to the machine and to the shell's loop: what it runs, pausing
		// it, and pacing it by the sound.
		void start_audio();
		void stop_audio();
		void submit_audio();
		std::string mount(const core::folder_path& directory);
		std::string open_path(const core::file_path& path, std::string_view args = {});
		std::string open_program_in(const core::folder_path& directory, const core::file_path& path,
		                            std::string_view args = {});
		void open_program();
		void open_folder();
		void toggle_pause();
		void toggle_sound();
		std::vector<ui::command_ptr> build_menus();
		void update_title();

		// Steps since the title last caught up with the program and the mode.
		int _title_steps = 0;
		// Emulated frame counter advanced on every exec step, for dos_wait and ui_state.
		uint64_t _step_frames = 0;
		std::deque<queued_key> _key_queue;
		std::deque<queued_mouse_event> _mouse_queue;
	};

	std::string unquote(std::string_view value)
	{
		if (value.size() >= 2 &&
		    ((value.front() == '"' && value.back() == '"') || (value.front() == '\'' && value.back() == '\'')))
		{
			value.remove_prefix(1);
			value.remove_suffix(1);
		}
		return std::string(value);
	}

	// Split at white space alone: a path may hold a comma, and so does -mcp-allow's
	// list of tiers.
	std::vector<std::string> dui_app::command_line_args(const std::string_view command_line)
	{
		std::vector<std::string> result;
		for (const auto part : core::split(command_line, true, core::is_white_space))
			result.emplace_back(unquote(part));
		return result;
	}

	picture_layout compute_layout(const core::sizei client)
	{
		picture_layout layout;
		if (!g_emulator) return layout;

		layout.width = g_emulator->width();
		layout.height = g_emulator->height();
		if (layout.width <= 0 || layout.height <= 0 || client.cx <= 0 || client.cy <= 0) return layout;

		layout.scale_x = std::max(1, client.cx / layout.width);
		layout.scale_y = std::max(1, client.cy / layout.height);
		while (layout.scale_x > layout.scale_y && layout.scale_x > 1) --layout.scale_x;
		if (layout.scale_y > layout.scale_x * 2) layout.scale_y = layout.scale_x * 2;

		layout.x = (client.cx - layout.width * layout.scale_x) / 2;
		layout.y = (client.cy - layout.height * layout.scale_y) / 2;
		return layout;
	}

	// Rebuilt only when the layout changes. The picture is what the content area
	// shows of the scaled screen: all of it, or its middle in a window too small
	// for the screen at one to one.
	void rebuild_picture(const picture_layout& layout)
	{
		const int first_x = std::max(0, layout.x);
		const int last_x = std::min(g_client.cx, layout.x + layout.width * layout.scale_x);
		const int first_y = std::max(0, layout.y);
		const int last_y = std::min(g_client.cy, layout.y + layout.height * layout.scale_y);

		if (!g_picture) g_picture = std::make_shared<core::surface>();
		g_picture->alloc({last_x - first_x, last_y - first_y}, core::pixel_format::bgrx8);

		g_columns.clear();
		for (int dx = first_x; dx < last_x; ++dx) g_columns.push_back((dx - layout.x) / layout.scale_x);
	}

	// Draws the current frame into the picture. False when there is nothing to
	// show yet.
	bool compose(const core::sizei client)
	{
		if (!g_emulator || client.cx <= 0 || client.cy <= 0) return false;

		const auto layout = compute_layout(client);
		if (layout.width <= 0 || layout.height <= 0) return false;

		if (layout != g_layout || client != g_client || !g_picture)
		{
			g_layout = layout;
			g_client = client;
			rebuild_picture(layout);
		}

		const uint32_t* source = g_emulator->framebuffer();
		if (source == nullptr || g_columns.empty()) return false;

		const int first_y = std::max(0, layout.y);
		const int rows = g_picture->dimensions().cy;

		for (int py = 0; py < rows; ++py)
		{
			const uint32_t* row = source +
			                      static_cast<size_t>((first_y + py - layout.y) / layout.scale_y) * layout.width;
			uint32_t* out = reinterpret_cast<uint32_t*>(g_picture->pixels_line(py));
			for (const int sx : g_columns) *out++ = row[sx];
		}
		return true;
	}

	// The picture comes scaled already - each axis by its own whole number, which
	// no single pixel aspect expresses - and never has room for a second multiple,
	// so by whole multiples the element draws it one to one, centred on black
	// where the layout places it.
	ui::element_ptr dui_app::make_content()
	{
		return std::make_unique<ui::surface_element>(ui::surface_element::style{.whole_multiples = true});
	}

	// Each frame is the same picture, so the element updates its texture in place
	// and presents the picture's region again, painting nothing.
	void dui_app::present()
	{
		if (compose(content_bounds().extent())) screen().present(g_picture, frame());
	}

	// A repaint composes the frame again at the content's size now, so a window
	// being sized shows the picture at its new scale. No frame is given: the
	// paint under way draws it.
	void dui_app::on_window_paint(render::draw_context& dc)
	{
		if (compose(content_bounds().extent())) screen().present(g_picture, ui::no_frame());
		shell::on_window_paint(dc);
	}

	// Through the same letterbox and scale the picture is drawn
	// with, so the pointer lands where the user sees it.
	bool dui_app::screen_point(const core::pointi loc, int& x, int& y) const
	{
		const auto screen = content_bounds();
		if (screen.is_empty()) return false;
		x = std::clamp((loc.x - screen.left - g_layout.x) / std::max(1, g_layout.scale_x), 0,
		               std::max(0, g_layout.width - 1));
		y = std::clamp((loc.y - screen.top - g_layout.y) / std::max(1, g_layout.scale_y), 0,
		               std::max(0, g_layout.height - 1));
		return screen.contains(loc);
	}

	// The driver's buttons are the left, the right and the middle, in that
	// order; the side buttons are none of them.
	std::optional<int> driver_button(const platform::pointer_button button)
	{
		switch (button)
		{
		case platform::pointer_button::left: return 0;
		case platform::pointer_button::right: return 1;
		case platform::pointer_button::middle: return 2;
		default: return std::nullopt;
		}
	}

	// The pointer over the screen is the machine's alone, so none of it goes to
	// the shell's element host: the content has no controller for it to find,
	// and a press or a double click that finds none paints the whole window again.
	bool dui_app::on_event(const ui::frame_event& event)
	{
		return ui::dispatch_or(event, [this](const ui::frame_event& e) { return shell::on_event(e); },
		                       [this](const ui::pointer_move_event& e)
		{
			if (!g_emulator) return;
			int x = 0, y = 0;
			screen_point(e.loc, x, y);
			g_emulator->mouse_move(x, y);
		},
		                       [this](const ui::pointer_down_event& e)
		{
			const auto button = driver_button(e.button);
			int x = 0, y = 0;
			if (button && screen_point(e.loc, x, y) && g_emulator) g_emulator->mouse_button(*button, true);
		},
		                       [this](const ui::pointer_up_event& e)
		{
			const auto button = driver_button(e.button);
			if (button && g_emulator) g_emulator->mouse_button(*button, false);
		}, [](const ui::double_click_event&) {},
		                       [this](const ui::focus_changed_event& e)
		{
			shell::on_event(e);
			if (!e.has_focus) release_all_keys();
		}, [this](const ui::activate_event& e)
		{
			shell::on_event(e);
			if (!e.is_active) release_all_keys();
		});
	}

	platform::drop_effect dui_app::drag_over(const platform::clipboard_data& data, platform::key_state, core::pointi)
	{
		return data.has_drop_files() ? platform::drop_effect::link : platform::drop_effect::none;
	}

	platform::drop_effect dui_app::drag_drop(platform::clipboard_data& data, platform::key_state, core::pointi)
	{
		if (!data.has_drop_files()) return platform::drop_effect::none;
		report(open_path(data.first_path()));
		return platform::drop_effect::link;
	}

	// The frames keep the device's time from now: one whenever the stream has
	// room for its sound, so the queue neither runs dry nor overflows as the
	// wall clock drifts from the device's.
	void dui_app::start_audio()
	{
		if (g_audio || !g_emulator || !platform::sound_init()) return;

		g_audio = platform::create_audio_stream(sound_sample_rate, 1, audio_blocks);
		if (!g_audio) return;
		g_emulator->set_audio_enabled(true);
		pace_by(g_audio);
	}

	// The wall clock paces the frames again.
	void dui_app::stop_audio()
	{
		if (g_audio)
		{
			pace_by(nullptr);
			g_audio->stop();
			g_audio.reset();
		}
		if (g_emulator) g_emulator->set_audio_enabled(false);
	}

	// Submits one frame of audio. A stream that refuses the frame it said it
	// had room for is let go of, and the machine runs on by the wall clock,
	// silent.
	void dui_app::submit_audio()
	{
		if (!g_audio || !g_audio->can_write() || !g_emulator) return;
		g_emulator->generate_audio(g_audio_block.data(), samples_per_frame);
		if (!g_audio->write(g_audio_block)) stop_audio();
	}

	// What could not be done, where something could not.
	void report(const std::string_view message)
	{
		if (message.empty()) return;
		platform::message_box(nullptr, message, "dui",
		                      {platform::message_box_buttons::ok, platform::message_box_icon::warning});
	}

	// Mounts a folder as the emulated drive and brings the shell up in it. Why
	// not, where it cannot.
	std::string dui_app::mount(const core::folder_path& directory)
	{
		if (!g_host) return "There is no emulated drive yet.";
		const auto absolute = platform::canonical_path(directory);
		const auto path = std::string(absolute.text().sv());
		if (!g_host->set_root(path.c_str())) return "Cannot use that folder as the emulated drive.";

		stop_audio();
		clear_agent_queues();
		g_emulator->start_shell();
		if (g_sound_on) start_audio();
		pause(false);
		update_title();
		return {};
	}

	// Accepts either a program or a folder, which is what a drop can be. Why
	// not, where it cannot.
	std::string dui_app::open_path(const core::file_path& path, const std::string_view args)
	{
		if (platform::is_directory(path))
		{
			// file_path treats a directory without a trailing separator as a
			// final component; rebuild the complete spelling to avoid mounting
			// its parent.
			return mount(core::folder_path(path.str()));
		}

		if (!platform::exists(path)) return "Cannot open that path.";

		// Refused before the folder is mounted, which would end whatever is running.
		const auto extension = path.extension();
		if (core::icmp(extension, ".exe") != 0 && core::icmp(extension, ".com") != 0)
			return "That file is not a DOS program.";

		const auto folder = path.folder();
		if (auto why = mount(folder.is_empty() ? platform::current_directory() : folder); !why.empty()) return why;
		const auto program = std::string(path.name().sv());
		const std::string arg_text(args);
		const bool ran = g_emulator->run_program(program.c_str(), arg_text.c_str());
		update_title();
		return ran ? std::string() : std::string("That file is not a DOS program.");
	}

	// Mounts `directory` as drive C: and runs `path` directly from its bytes,
	// so a program living outside that folder can browse or operate on it.
	std::string dui_app::open_program_in(const core::folder_path& directory, const core::file_path& path,
	                                     const std::string_view args)
	{
		if (!platform::exists(path) || platform::is_directory(path)) return "Cannot open that path.";

		const auto extension = path.extension();
		if (core::icmp(extension, ".exe") != 0 && core::icmp(extension, ".com") != 0)
			return "That file is not a DOS program.";

		const auto image = platform::blob_from_file(path);
		if (image.empty() || image.size() > 0x100000) return "Cannot read that program.";

		if (auto why = mount(directory); !why.empty()) return why;
		const auto dos_path = "C:\\" + std::string(path.name().sv());
		const std::string arg_text(args);
		const bool ran = g_emulator->run_image(image.data(), uint32_t(image.size()), dos_path.c_str(),
		                                       arg_text.c_str());
		update_title();
		return ran ? std::string() : std::string("That file is not a DOS program.");
	}

	void dui_app::open_program()
	{
		const std::vector<platform::file_dialog_filter> filters = {
			{"DOS programs", "*.exe;*.com"},
			{"All files", "*.*"},
		};
		std::vector<core::file_path> paths;
		if (platform::prompt_for_open_paths(nullptr, paths, filters, false) && !paths.empty())
			report(open_path(paths.front()));
	}

	void dui_app::open_folder()
	{
		core::folder_path folder;
		if (platform::browse_for_folder(nullptr, folder)) report(mount(folder));
	}

	void dui_app::toggle_pause()
	{
		pause(!paused());
		update_title();
	}

	void dui_app::toggle_sound()
	{
		g_sound_on = !g_sound_on;
		if (g_sound_on) start_audio();
		else stop_audio();
	}

	// The id names the command to an agent's command_run, whatever its text says: its menu's path, file_open_program.
	ui::command_ptr make_command(std::string_view id, std::string_view text, std::function<void()> invoke = {},
	                             platform::key key = platform::key::none, uint32_t key_state = 0,
	                             bool checkable = false, bool checked = false)
	{
		auto command = std::make_shared<ui::command>();
		command->id = id;
		command->text = text;
		command->invoke = std::move(invoke);
		command->checkable = checkable;
		command->checked = checked;
		if (key != platform::key::none) command->accelerators.push_back({key, key_state});
		return command;
	}

	// Child menus are built when opened, so checked state is current. The menus are the shell's, which the
	// application is, so their commands reach it directly.
	std::vector<ui::command_ptr> dui_app::build_menus()
	{
		auto file = make_command("file", "&File");
		file->menu = [this]
		{
			std::vector<ui::command_ptr> children;
			children.push_back(make_command("file_open_program", "&Open Program...", [this] { open_program(); },
			                                platform::key::o, platform::keyboard_accelerator_t::primary));
			children.push_back(make_command("file_open_folder", "Open &Folder...", [this] { open_folder(); }));
			children.push_back(nullptr);
			children.push_back(make_command("file_exit", "E&xit", [this] { window().close(); }));
			return children;
		};

		// What the emulated PC does, and whether its speaker and AdLib are heard.
		auto machine_menu = make_command("machine", "&Machine");
		machine_menu->menu = [this]
		{
			std::vector<ui::command_ptr> children;
			children.push_back(make_command("machine_reset", "&Reset", [this]
			{
				if (!g_emulator) return;
				// Back to a prompt the user can see and type at, as opening a
				// folder does: a paused machine would keep showing the old
				// picture under a title that says command prompt.
				clear_agent_queues();
				g_emulator->start_shell();
				pause(false);
				update_title();
			}, platform::key::r, platform::keyboard_accelerator_t::primary));
			children.push_back(make_command("machine_pause", "&Pause", [this] { toggle_pause(); }, platform::key::f9, 0,
			                                true, paused()));
			children.push_back(nullptr);
			children.push_back(make_command("machine_sound", "&Sound", [this] { toggle_sound(); }, platform::key::none,
			                                0, true, g_sound_on));
			return children;
		};
		auto help = make_command("help", "&Help");
		help->menu = []
		{
			return std::vector<ui::command_ptr>{make_command("help_about_dui", "&About dui", []
			{
				platform::message_box(
					nullptr,
					"dui\n\nA DOS program emulator built on libdos: 8086/80186, VGA/EGA/CGA, AdLib and "
					"PC speaker, with DOS and BIOS services mapped rather than emulated.\n\n"
					"https://github.com/ZacWalk/libdos",
					"About dui", {platform::message_box_buttons::ok, platform::message_box_icon::none});
			})};
		};

		return {std::move(file), std::move(machine_menu), std::move(help)};
	}

	// What the title and an agent's view say is running: the program, or the prompt.
	const char* running(const machine_state& s)
	{
		if (s.shell.program[0] != 0) return s.shell.program;
		return s.shell.active ? "command prompt" : "no program";
	}

	void dui_app::update_title()
	{
		if (!g_emulator) return;
		const machine_state& s = g_emulator->state();
		window().title(std::format("dui - {} - mode {:02X}h {}x{}{}", running(s), s.vga.mode, s.vga.width, s.vga.height,
		                           paused() ? " - paused" : ""));
	}

	machine_key dui_app::translate_key(const platform::key key)
	{
		if (key == platform::key::escape) return machine_key::escape;
		if (key == platform::key::f1) return machine_key::f1;
		if (key == platform::key::f2) return machine_key::f2;
		if (key == platform::key::f3) return machine_key::f3;
		if (key == platform::key::f4) return machine_key::f4;
		if (key == platform::key::f5) return machine_key::f5;
		if (key == platform::key::f6) return machine_key::f6;
		if (key == platform::key::f7) return machine_key::f7;
		if (key == platform::key::f8) return machine_key::f8;
		if (key == platform::key::f9) return machine_key::f9;
		if (key == platform::key::f10) return machine_key::f10;
		if (key == platform::key::f11) return machine_key::f11;
		if (key == platform::key::f12) return machine_key::f12;
		if (key == platform::key::backspace) return machine_key::backspace;
		if (key == platform::key::tab) return machine_key::tab;
		if (key == platform::key::enter) return machine_key::enter;
		if (key == platform::key::shift || key == platform::key::left_shift || key == platform::key::right_shift)
			return machine_key::left_shift;
		if (key == platform::key::control || key == platform::key::left_control || key == platform::key::right_control)
			return machine_key::left_ctrl;
		if (key == platform::key::alt || key == platform::key::left_alt || key == platform::key::right_alt)
			return machine_key::left_alt;
		if (key == platform::key::caps_lock) return machine_key::caps_lock;
		if (key == platform::key::space) return machine_key::space;
		if (key == platform::key::page_up) return machine_key::page_up;
		if (key == platform::key::page_down) return machine_key::page_down;
		if (key == platform::key::end) return machine_key::end;
		if (key == platform::key::home) return machine_key::home;
		if (key == platform::key::left) return machine_key::left;
		if (key == platform::key::up) return machine_key::up;
		if (key == platform::key::right) return machine_key::right;
		if (key == platform::key::down) return machine_key::down;
		if (key == platform::key::insert) return machine_key::insert;
		if (key == platform::key::del) return machine_key::del;
		if (key == platform::key::num_lock) return machine_key::num_lock;
		if (key == platform::key::scroll_lock) return machine_key::scroll_lock;
		if (key == platform::key::minus) return machine_key::minus;
		if (key == platform::key::equal) return machine_key::equals;
		if (key == platform::key::semicolon) return machine_key::semicolon;
		if (key == platform::key::slash) return machine_key::slash;
		if (key == platform::key::grave) return machine_key::backtick;
		if (key == platform::key::left_bracket) return machine_key::left_bracket;
		if (key == platform::key::backslash) return machine_key::backslash;
		if (key == platform::key::right_bracket) return machine_key::right_bracket;
		if (key == platform::key::apostrophe) return machine_key::quote;
		if (key == platform::key::comma) return machine_key::comma;
		if (key == platform::key::period) return machine_key::period;
		if (key == platform::key::numpad_multiply) return machine_key::keypad_star;
		if (key == platform::key::numpad_add) return machine_key::keypad_plus;
		if (key == platform::key::numpad_subtract) return machine_key::keypad_minus;
		if (key == platform::key::numpad_divide) return machine_key::keypad_slash;
		if (key == platform::key::numpad_decimal) return machine_key::keypad_period;

		// The digit row runs 1..9 then 0, which is the order of its scancodes.
		if (platform::is_digit(key))
			return machine_key(int(machine_key::num1) +
			                   ((std::to_underlying(key) - std::to_underlying(platform::key::d0) + 9) % 10));

		if (platform::is_letter(key))
		{
			static constexpr machine_key letters[26] = {
				machine_key::a, machine_key::b, machine_key::c, machine_key::d, machine_key::e, machine_key::f,
				machine_key::g, machine_key::h, machine_key::i, machine_key::j, machine_key::k, machine_key::l,
				machine_key::m, machine_key::n, machine_key::o, machine_key::p, machine_key::q, machine_key::r,
				machine_key::s, machine_key::t, machine_key::u, machine_key::v, machine_key::w, machine_key::x,
				machine_key::y, machine_key::z,
			};
			return letters[std::to_underlying(key) - std::to_underlying(platform::key::a)];
		}

		if (platform::is_numpad_digit(key))
			return machine_key(int(machine_key::keypad0) +
			                   (std::to_underlying(key) - std::to_underlying(platform::key::numpad0)));

		return machine_key::none;
	}

	void press_key(const machine_key key)
	{
		if (!g_emulator) return;
		g_emulator->key_down(key);
		if (key != machine_key::none) g_keys_down[size_t(key)] = true;
	}

	void release_key(const machine_key key)
	{
		if (!g_emulator || key == machine_key::none) return;
		g_emulator->key_up(key);
		g_keys_down[size_t(key)] = false;
	}

	// The window no longer hears about the keys it has, so it lets go of them.
	// A focus change can also come while the window is being torn down.
	void release_all_keys()
	{
		if (!g_emulator) return;
		for (size_t i = 0; i < g_keys_down.size(); ++i)
			if (g_keys_down[i]) release_key(machine_key(i));
	}

	std::string_view render_mode_name(const vga_render_mode mode)
	{
		switch (mode)
		{
		case vga_render_mode::text: return "text";
		case vga_render_mode::cga2: return "cga2";
		case vga_render_mode::cga4: return "cga4";
		case vga_render_mode::planar4: return "planar4";
		case vga_render_mode::linear8: return "linear8";
		}
		return "unknown";
	}

	std::string dui_app::read_text_screen()
	{
		if (!g_emulator) return {};
		const machine_state& s = g_emulator->state();
		if (s.vga.render_mode != vga_render_mode::text) return {};
		std::string text(size_t(s.vga.text_rows) * (size_t(s.vga.text_columns) + 1) + 1, '\0');
		text.resize(size_t(g_emulator->text_screen(text.data(), int(text.size()))));
		while (!text.empty() && text.back() == '\n') text.pop_back();
		return text;
	}

	core::mcp::tool_result dui_app::view_result(const std::optional<bool> matched)
	{
		core::json::writer json;
		json.object();
		if (matched) json.boolean("matched", *matched);
		auto text = agent_view(json, 20);
		json.end_object();
		return core::mcp::structured_result(std::move(text), json.str());
	}

	void dui_app::clear_agent_queues()
	{
		_key_queue.clear();
		_mouse_queue.clear();
		release_all_keys();
	}

	void dui_app::pump_agent_queues()
	{
		if (!g_emulator) return;
		while (!_key_queue.empty())
		{
			const auto item = _key_queue.front();
			_key_queue.pop_front();
			if (item.key != machine_key::none)
			{
				if (item.down) press_key(item.key);
				else release_key(item.key);
			}
			if (item.step_frame) break;
		}
		while (!_mouse_queue.empty())
		{
			auto& item = _mouse_queue.front();
			if (item.frames_wait > 0)
			{
				--item.frames_wait;
				break;
			}
			if (item.x >= 0 && item.y >= 0) g_emulator->mouse_move(item.x, item.y);
			if (item.button >= 0) g_emulator->mouse_button(item.button, item.down);
			_mouse_queue.pop_front();
		}
	}

	core::mcp::server_info dui_app::agent_info()
	{
		return {.name = "dui",
		        .version = "1.0.0",
		        .instructions =
		            "dui is a DOS program emulator (8086/80186/386, VGA/EGA/CGA, INT 33h mouse, AdLib and PC speaker) "
		            "with a host folder mounted as drive C:. Start with ui_state to see the running program, video "
		            "mode and 80x25 text screen (or screenshot for graphics modes). Use dos_open to mount a folder or "
		            "run a .exe/.com (optionally with root and args), dos_type to type commands or send special/Alt/"
		            "function keys and wait for output, dos_wait to wait for screen text or the prompt, dos_mouse to "
		            "click DOS pixel or text-cell coordinates, dos_step to pause and advance exact frames, and "
		            "dos_debug to inspect CPU registers, disassembly and memory. For held game keys, use ui_input "
		            "(key-down, hold, key-up). Call help for details."};
	}

	std::vector<std::pair<std::string, std::string>> dui_app::agent_help()
	{
		return {
			{"overview",
		     "Controlling a DOS program in dui:\n"
		     "- ui_state reads the running program, prompt status, video mode, cursor, fault/exit state, drive C: "
		     "folder, mouse position and (in text modes) the full text screen.\n"
		     "- dos_open mounts a folder as C: or launches a .exe/.com (with optional root folder, args, wait_text "
		     "or wait_prompt).\n"
		     "- dos_type types text and/or named keys (including Alt/Ctrl/Shift/F1-F12/arrows directly into DOS, "
		     "bypassing the menu bar) paced frame-by-frame, and can wait for wait_text or wait_prompt.\n"
		     "- dos_wait waits for text to appear/disappear on the text screen, for a program to return to the "
		     "prompt, or for N emulated frames.\n"
		     "- dos_mouse moves, clicks or drags in DOS pixel (x, y) or text-cell (col, row) coordinates.\n"
		     "- dos_step pauses and executes an exact number of emulated frames synchronously.\n"
		     "- dos_debug reads 8086/386 registers, DOS memory/handles, disassembly at CS:IP and optional RAM bytes.\n"
		     "- command_run machine_reset returns to the C:\\> prompt; machine_pause toggles pause; screenshot "
		     "captures graphics modes."},
			{"keys",
		     "Key names accepted by dos_type's keys array (optional ctrl+, shift+, alt+ prefixes):\n"
		     "  enter, escape, space, tab, backspace, delete, insert, home, end, page-up, page-down,\n"
		     "  up, down, left, right, f1..f12, a..z, 0..9, minus, equals, left-bracket, right-bracket,\n"
		     "  backslash, semicolon, quote, grave, comma, period, slash, numpad0..numpad9.\n"
		     "Unlike interactive keyboard input, dos_type delivers Alt+key and F10 directly to the DOS guest rather "
		     "than the menu bar. For holding movement/fire keys over time in games, use ui_input's hold/key-down."},
		};
	}

	// What an agent's session adds to the generic tools: launching DOS programs,
	// paced keyboard and mouse control, waiting on screen output, deterministic
	// frame stepping, and CPU/memory inspection.
	void dui_app::add_agent_tools(ui::agent_host& host)
	{
		auto wait_condition = [this](const core::mcp::call_ptr& call, const std::string_view tool_name,
		                             const std::string& wait_text, const std::string& wait_gone, const bool wait_prompt,
		                             const std::optional<uint64_t> target_frame, const double timeout_s)
		{
			auto ready = [this, wait_text, wait_gone, wait_prompt, target_frame]
			{
				if (!g_emulator) return true;
				if (!_key_queue.empty() || !_mouse_queue.empty()) return false;
				const machine_state& s = g_emulator->state();
				if (s.faulted || s.exited) return true;
				if (target_frame && _step_frames < *target_frame) return false;
				if (wait_prompt && !(s.shell.active && !s.shell.program_running)) return false;
				if (!wait_text.empty() || !wait_gone.empty())
				{
					const auto screen = read_text_screen();
					if (!wait_text.empty() && core::ifind(screen, wait_text) == std::string_view::npos) return false;
					if (!wait_gone.empty() && core::ifind(screen, wait_gone) != std::string_view::npos) return false;
				}
				return true;
			};
			agent()->answer_when(call, tool_name, std::move(ready), 0.0, timeout_s, false,
			                     [this](const bool met) { return view_result(met); });
		};

		{
			core::mcp::tool open;
			open.name = "dos_open";
			open.title = "Open a DOS program or folder";
			open.description =
				"Mounts a folder as drive C: and brings up the prompt in it, or runs a .exe/.com program (mounting "
				"its folder, or root when given, as drive C:) with optional command-line args. Optionally waits for "
				"wait_text on the text screen or wait_prompt for the program to finish.";
			open.input_schema =
				R"json({"type":"object","properties":{"path":{"type":"string","minLength":1,"description":"Full path of a .exe, .com, or folder"},"root":{"type":"string","description":"Optional host folder to mount as drive C: while running path from its image (like -r)"},"args":{"type":"string","description":"Optional command-line arguments passed to the DOS program"},"wait_text":{"type":"string","description":"Wait until this text appears on the text screen (case-insensitive)"},"wait_prompt":{"type":"boolean","description":"Wait until the program exits back to the C:\\> prompt"},"wait_s":{"type":"number","minimum":0,"maximum":60,"description":"Max seconds to wait when wait_text or wait_prompt is given (default 5)"}},"required":["path"],"additionalProperties":false})json";
			open.handler = [this, wait_condition](const core::mcp::call_ptr& call)
			{
				const auto path = call->text("path");
				const auto root = call->text("root");
				const auto args = call->text("args");
				const auto why = root.empty() ? open_path(core::file_path(path), args)
				                              : open_program_in(core::folder_path(root), core::file_path(path), args);
				if (!why.empty()) return call->finish(core::mcp::tool_result::error(why));

				const auto wait_text = call->text("wait_text");
				const auto wait_prompt = call->flag("wait_prompt", false);
				if (wait_text.empty() && !wait_prompt) return call->finish(view_result());
				wait_condition(call, "dos_open", wait_text, {}, wait_prompt, std::nullopt,
				               call->number("wait_s").value_or(5.0));
			};
			host.add(std::move(open), ui::agent_tier::write, true);
		}

		{
			core::mcp::tool type;
			type.name = "dos_type";
			type.title = "Type text or keys into DOS";
			type.description =
				"Injects text and/or named keys directly into the emulated DOS keyboard controller, paced "
				"frame-by-frame so neither the 8042 queue nor the BIOS buffer overflows. Unlike interactive keys, "
				"Alt+key chords and F10 go directly to the DOS program rather than the menu bar. Optionally waits "
				"after typing for wait_text or wait_prompt.";
			type.input_schema =
				R"json({"type":"object","properties":{"text":{"type":"string","description":"Text to type (\\n or \\r presses Enter, \\t Tab, \\b Backspace)"},"keys":{"type":"array","items":{"type":"string"},"description":"Named keys or chords to press after text, e.g. [\"f1\",\"down\",\"alt+x\",\"enter\"]"},"wait_text":{"type":"string","description":"Wait until this text appears on the text screen after typing"},"wait_prompt":{"type":"boolean","description":"Wait until the program returns to the C:\\> prompt after typing"},"wait_s":{"type":"number","minimum":0,"maximum":60,"description":"Max seconds to wait (default 10)"}},"additionalProperties":false})json";
			type.handler = [this, wait_condition](const core::mcp::call_ptr& call)
			{
				if (!g_emulator) return call->finish(core::mcp::tool_result::error("The emulator is not running."));
				if (paused())
				{
					return call->finish(core::mcp::tool_result::error(
						"The machine is paused: resume with command_run machine_pause first."));
				}

				const auto text = call->text("text");
				const auto keys = call->texts("keys");
				if (text.empty() && keys.empty())
				{
					return call->finish(core::mcp::tool_result::error("Provide text, keys, or both for dos_type."));
				}

				std::vector<queued_key> pending;
				const auto push_chord =
					[&pending](const machine_key key, const bool ctrl, const bool shift, const bool alt)
				{
					if (ctrl) pending.push_back({machine_key::left_ctrl, true, false});
					if (shift) pending.push_back({machine_key::left_shift, true, false});
					if (alt) pending.push_back({machine_key::left_alt, true, false});
					pending.push_back({key, true, true});
					pending.push_back({key, false, !(alt || shift || ctrl)});
					if (alt) pending.push_back({machine_key::left_alt, false, !(shift || ctrl)});
					if (shift) pending.push_back({machine_key::left_shift, false, !ctrl});
					if (ctrl) pending.push_back({machine_key::left_ctrl, false, true});
				};

				const std::string_view text_sv(text);
				for (auto it = text_sv.begin(); it < text_sv.end();)
				{
					const auto c = static_cast<char32_t>(core::pop_utf8_char(it, text_sv.end()));
					if (c == '\r')
					{
						if (it < text_sv.end() && *it == '\n') ++it;
						push_chord(machine_key::enter, false, false, false);
						continue;
					}
					if (c == '\b')
					{
						push_chord(machine_key::backspace, false, false, false);
						continue;
					}
					platform::key pk = platform::key::none;
					bool shift = false;
					if (!ui::key_for_character(c, pk, shift))
					{
						return call->finish(core::mcp::tool_result::error(
							std::format("Cannot map character U+{:04X} to a DOS key.", static_cast<uint32_t>(c))));
					}
					const auto mk = translate_key(pk);
					if (mk == machine_key::none)
					{
						return call->finish(core::mcp::tool_result::error(
							std::format("Unsupported DOS key for character U+{:04X}.", static_cast<uint32_t>(c))));
					}
					push_chord(mk, false, shift, false);
				}

				for (const auto& chord : keys)
				{
					platform::key pk = platform::key::none;
					platform::key_state mods;
					if (!ui::parse_key_chord(chord, pk, mods))
					{
						return call->finish(
							core::mcp::tool_result::error(std::format("Unknown key chord '{}'.", chord)));
					}
					const auto mk = translate_key(pk);
					if (mk == machine_key::none)
					{
						return call->finish(
							core::mcp::tool_result::error(std::format("Key '{}' has no DOS mapping.", chord)));
					}
					push_chord(mk, mods.control, mods.shift, mods.alt);
				}

				for (const auto& item : pending) _key_queue.push_back(item);
				const auto wait_text = call->text("wait_text");
				const auto wait_prompt = call->flag("wait_prompt", false);
				// Allow enough time for the queued keys to drain at ~30 keys/sec plus wait_s.
				const double min_drain = static_cast<double>(pending.size()) / 20.0 + 1.0;
				const double timeout_s = std::max(min_drain, call->number("wait_s").value_or(10.0));
				// After keys finish draining, run 2 extra frames so the guest renders its response.
				const auto settle_frame = wait_text.empty() && !wait_prompt
				                              ? std::optional<uint64_t>(_step_frames + pending.size() + 2)
				                              : std::nullopt;
				wait_condition(call, "dos_type", wait_text, {}, wait_prompt, settle_frame, timeout_s);
			};
			host.add(std::move(type), ui::agent_tier::write, true);
		}

		{
			core::mcp::tool wait;
			wait.name = "dos_wait";
			wait.title = "Wait for DOS screen or state";
			wait.description =
				"Waits until text appears (text) or disappears (gone) on the DOS text screen, the program returns "
				"to the C:\\> prompt (prompt), or a number of emulated frames elapse (frames), then returns the "
				"updated state and text screen.";
			wait.input_schema =
				R"json({"type":"object","properties":{"text":{"type":"string","description":"Substring to wait for on the text screen (case-insensitive)"},"gone":{"type":"string","description":"Substring to wait to disappear from the text screen"},"prompt":{"type":"boolean","description":"Wait until the C:\\> command prompt is active"},"frames":{"type":"integer","minimum":1,"maximum":3600,"description":"Wait until at least this many emulated frames have elapsed"},"timeout_s":{"type":"number","minimum":0,"maximum":60,"description":"Max seconds to wait (default 10)"}},"additionalProperties":false})json";
			wait.annotations.read_only = true;
			wait.handler = [this, wait_condition](const core::mcp::call_ptr& call)
			{
				if (!g_emulator) return call->finish(core::mcp::tool_result::error("The emulator is not running."));
				const auto text = call->text("text");
				const auto gone = call->text("gone");
				const auto prompt = call->flag("prompt", false);
				const auto frames = call->number("frames");
				if (text.empty() && gone.empty() && !prompt && !frames)
				{
					return call->finish(core::mcp::tool_result::error(
						"Specify at least one condition: text, gone, prompt, or frames."));
				}
				const std::optional<uint64_t> target_frame = frames ? std::optional<uint64_t>(
																		  _step_frames + static_cast<uint64_t>(*frames))
				                                                    : std::nullopt;
				wait_condition(call, "dos_wait", text, gone, prompt, target_frame,
				               call->number("timeout_s").value_or(10.0));
			};
			host.add(std::move(wait), ui::agent_tier::read, true);
		}

		{
			core::mcp::tool mouse;
			mouse.name = "dos_mouse";
			mouse.title = "Control the DOS mouse";
			mouse.description =
				"Moves, clicks, double-clicks, presses, releases or drags the emulated INT 33h mouse directly in "
				"DOS coordinates: either graphics pixels (x, y) or 0-based text cells (col, row) in text modes.";
			mouse.input_schema =
				R"json({"type":"object","properties":{"action":{"type":"string","enum":["move","click","double_click","right_click","middle_click","down","up","drag"],"description":"Mouse action (default click)"},"x":{"type":"integer","minimum":0,"description":"DOS framebuffer X pixel"},"y":{"type":"integer","minimum":0,"description":"DOS framebuffer Y pixel"},"col":{"type":"integer","minimum":0,"description":"0-based text column (text modes only)"},"row":{"type":"integer","minimum":0,"description":"0-based text row (text modes only)"},"to_x":{"type":"integer","minimum":0,"description":"Destination X pixel for drag"},"to_y":{"type":"integer","minimum":0,"description":"Destination Y pixel for drag"},"to_col":{"type":"integer","minimum":0,"description":"Destination text column for drag"},"to_row":{"type":"integer","minimum":0,"description":"Destination text row for drag"},"button":{"type":"string","enum":["left","right","middle"],"description":"Mouse button for down, up or drag (default left)"}},"additionalProperties":false})json";
			mouse.handler = [this, wait_condition](const core::mcp::call_ptr& call)
			{
				if (!g_emulator) return call->finish(core::mcp::tool_result::error("The emulator is not running."));
				const machine_state& s = g_emulator->state();
				const auto resolve_point = [&](const std::string_view kx, const std::string_view ky,
				                               const std::string_view kcol, const std::string_view krow, int& ox,
				                               int& oy, std::string& why) -> bool
				{
					if (call->has(kcol) || call->has(krow))
					{
						if (s.vga.render_mode != vga_render_mode::text || s.vga.text_columns <= 0 ||
						    s.vga.text_rows <= 0)
						{
							why = "col/row coordinates are only valid in text modes; use x/y pixels instead.";
							return false;
						}
						const int c = std::clamp(static_cast<int>(call->number(kcol).value_or(0)), 0,
						                         s.vga.text_columns - 1);
						const int r = std::clamp(static_cast<int>(call->number(krow).value_or(0)), 0,
						                         s.vga.text_rows - 1);
						ox = (c * s.vga.width + s.vga.width / 2) / s.vga.text_columns;
						oy = (r * s.vga.height + s.vga.height / 2) / s.vga.text_rows;
						return true;
					}
					if (call->has(kx) || call->has(ky))
					{
						ox = std::clamp(static_cast<int>(call->number(kx).value_or(0)), 0,
						                std::max(0, s.vga.width - 1));
						oy = std::clamp(static_cast<int>(call->number(ky).value_or(0)), 0,
						                std::max(0, s.vga.height - 1));
						return true;
					}
					return false;
				};

				const auto action = call->text("action", "click");
				const auto button_name = call->text("button", "left");
				const int btn = button_name == "right" ? 1 : button_name == "middle" ? 2 : 0;

				int x = -1, y = -1;
				std::string why;
				const bool has_start = resolve_point("x", "y", "col", "row", x, y, why);
				if (!why.empty()) return call->finish(core::mcp::tool_result::error(why));
				if ((action == "move" || action == "drag") && !has_start)
				{
					return call->finish(
						core::mcp::tool_result::error("Provide x/y or col/row coordinates for this mouse action."));
				}

				if (action == "move")
				{
					g_emulator->mouse_move(x, y);
					return call->finish(view_result());
				}
				if (action == "down" || action == "up")
				{
					if (has_start) g_emulator->mouse_move(x, y);
					g_emulator->mouse_button(btn, action == "down");
					return call->finish(view_result());
				}

				if (paused())
				{
					return call->finish(core::mcp::tool_result::error(
						"The machine is paused: resume first or use down/up with dos_step."));
				}

				if (action == "drag")
				{
					int tx = -1, ty = -1;
					if (!resolve_point("to_x", "to_y", "to_col", "to_row", tx, ty, why))
					{
						return call->finish(core::mcp::tool_result::error(
							why.empty() ? "Provide to_x/to_y or to_col/to_row for drag." : why));
					}
					_mouse_queue.push_back({0, x, y, btn, true});
					_mouse_queue.push_back({2, (x + tx) / 2, (y + ty) / 2, -1, false});
					_mouse_queue.push_back({2, tx, ty, -1, false});
					_mouse_queue.push_back({2, tx, ty, btn, false});
				}
				else
				{
					const int click_btn = action == "right_click" ? 1 : action == "middle_click" ? 2 : btn;
					_mouse_queue.push_back({0, x, y, click_btn, true});
					_mouse_queue.push_back({2, x, y, click_btn, false});
					if (action == "double_click")
					{
						_mouse_queue.push_back({2, x, y, click_btn, true});
						_mouse_queue.push_back({2, x, y, click_btn, false});
					}
				}
				wait_condition(call, "dos_mouse", {}, {}, false, _step_frames + 8, 5.0);
			};
			host.add(std::move(mouse), ui::agent_tier::write, true);
		}

		{
			core::mcp::tool step_tool;
			step_tool.name = "dos_step";
			step_tool.title = "Step DOS frames";
			step_tool.description =
				"Executes an exact number of emulated frames (60 Hz) synchronously and redraws the screen. Leaves "
				"the machine paused by default (pause_after=true) for deterministic frame-by-frame inspection or "
				"control.";
			step_tool.input_schema =
				R"json({"type":"object","properties":{"frames":{"type":"integer","minimum":1,"maximum":600,"description":"Number of frames to execute (default 1)"},"pause_after":{"type":"boolean","description":"Leave the machine paused after stepping (default true)"}},"additionalProperties":false})json";
			step_tool.handler = [this](const core::mcp::call_ptr& call)
			{
				if (!g_emulator) return call->finish(core::mcp::tool_result::error("The emulator is not running."));
				const int frames = static_cast<int>(call->number("frames").value_or(1));
				const bool pause_after = call->flag("pause_after", true);
				for (int i = 0; i < frames && !g_emulator->exited(); ++i)
				{
					pump_agent_queues();
					g_emulator->exec(g_emulator->cycles_per_frame());
					++_step_frames;
				}
				pause(pause_after);
				present();
				update_title();
				call->finish(view_result());
			};
			host.add(std::move(step_tool), ui::agent_tier::write, true);
		}

		{
			core::mcp::tool dbg;
			dbg.name = "dos_debug";
			dbg.title = "Inspect DOS CPU, state and memory";
			dbg.description =
				"Reads the emulated 8086/386 CPU registers, flags, DOS memory and open files, disassembly around "
				"CS:IP, and optionally a hex/ASCII dump of real-mode memory at segment:offset. Side-effect free.";
			dbg.input_schema =
				R"json({"type":"object","properties":{"segment":{"type":"integer","minimum":0,"maximum":65535,"description":"Real-mode segment for optional memory dump"},"offset":{"type":"integer","minimum":0,"maximum":65535,"description":"Offset within segment (default 0)"},"length":{"type":"integer","minimum":1,"maximum":1024,"description":"Number of bytes to read when segment or offset is given (default 64)"}},"additionalProperties":false})json";
			dbg.annotations.read_only = true;
			dbg.annotations.idempotent = true;
			dbg.handler = [](const core::mcp::call_ptr& call)
			{
				if (!g_emulator) return call->finish(core::mcp::tool_result::error("The emulator is not running."));
				machine_state& s = g_emulator->state();
				debug_state state{};
				debug_capture(s, state);

				char formatted[2048] = {};
				debug_format(state, formatted, int(sizeof(formatted)));
				std::string text(formatted);

				core::json::writer json;
				json.object();
				json.key("registers")
					.object()
					.integer("ax", state.ax)
					.integer("bx", state.bx)
					.integer("cx", state.cx)
					.integer("dx", state.dx)
					.integer("si", state.si)
					.integer("di", state.di)
					.integer("bp", state.bp)
					.integer("sp", state.sp)
					.integer("cs", state.cs)
					.integer("ds", state.ds)
					.integer("es", state.es)
					.integer("ss", state.ss)
					.integer("ip", state.ip)
					.integer("flags", state.flags)
					.end_object();
				json.integer("cycles", static_cast<int64_t>(state.cycles));
				json.text("video_mode", std::format("{:02X}h", state.video_mode));
				json.integer("psp_segment", state.psp_segment);
				json.integer("dta", state.dta);
				json.integer("free_paragraphs", state.free_paragraphs);
				json.integer("largest_block", state.largest_block);
				json.integer("open_files", state.open_files);
				json.integer("timer_ticks", state.timer_ticks);
				json.boolean("adlib_active", state.adlib_active);
				json.boolean("faulted", s.faulted);
				if (s.error[0] != 0) json.text("error", s.error);

				json.key("disassembly").array();
				for (const auto& insn : state.code)
				{
					if (insn.text[0] == 0) continue;
					json.object().text("bytes", insn.bytes).text("text", insn.text).end_object();
				}
				json.end_array();

				if (call->has("segment") || call->has("offset"))
				{
					const auto seg = static_cast<uint16_t>(call->number("segment").value_or(state.ds));
					const auto off = static_cast<uint16_t>(call->number("offset").value_or(0));
					const int len = static_cast<int>(call->number("length").value_or(64));
					const uint32_t base = linear_address(seg, off);
					std::string hex;
					std::string ascii;
					hex.reserve(size_t(len) * 3);
					ascii.reserve(size_t(len));
					for (int i = 0; i < len; ++i)
					{
						const uint8_t b = mem_read8(s, base + uint32_t(i));
						if (i > 0) hex += ' ';
						hex += std::format("{:02X}", b);
						ascii += (b >= 32 && b < 127) ? static_cast<char>(b) : '.';
					}
					json.key("memory")
						.object()
						.integer("segment", seg)
						.integer("offset", off)
						.integer("linear", base)
						.integer("length", len)
						.text("hex", hex)
						.text("ascii", ascii)
						.end_object();
					text += std::format("\nMemory {:04X}:{:04X} ({} bytes): {}", seg, off, len, hex);
				}

				json.end_object();
				call->finish(core::mcp::structured_result(std::move(text), json.str()));
			};
			host.add(std::move(dbg), ui::agent_tier::read, true);
		}
	}

	// Exit would end the session, so it is the watching user's alone.
	std::vector<ui::agent_command> dui_app::agent_commands()
	{
		auto commands = shell::agent_commands();
		for (auto& c : commands)
		{
			if (c.name != "file_exit") continue;
			c.need = ui::agent_tier::refused;
			c.why = "ends the session: close the session's input instead";
			c.user_may_run = true;
		}
		return commands;
	}

	// What ui_state and the tools that act say the window shows: what the title
	// says, the folder that is drive C:, whether it is heard, cursor/mouse/fault
	// state, and in a text mode the screen's text, which ui_state reads out too.
	std::string dui_app::agent_view(core::json::writer& json, const size_t listed)
	{
		if (!g_emulator) return {};
		const machine_state& s = g_emulator->state();
		const bool paused = shell::paused();
		const uint8_t page = s.vga.page < 8 ? s.vga.page : 0;
		json.text("program", s.shell.program).boolean("prompt", s.shell.active && !s.shell.program_running);
		json.text("mode", std::format("{:02X}h", s.vga.mode)).text("render_mode", render_mode_name(s.vga.render_mode));
		json.integer("width", s.vga.width).integer("height", s.vga.height);
		json.boolean("paused", paused).boolean("sound", g_sound_on);
		json.text("drive", g_host ? g_host->root() : "");
		json.boolean("faulted", s.faulted).boolean("exited", s.exited).integer("exit_code", s.exit_code);
		if (s.error[0] != 0) json.text("error", s.error);
		json.integer("frame", static_cast<int64_t>(_step_frames)).integer("cycles", static_cast<int64_t>(s.cycles));
		json.key("mouse")
			.object()
			.integer("x", s.bios.mouse.x)
			.integer("y", s.bios.mouse.y)
			.integer("buttons", s.bios.mouse.buttons)
			.end_object();

		auto text = std::format("{} in mode {:02X}h, {}x{}{}{}", running(s), s.vga.mode, s.vga.width, s.vga.height,
		                        paused ? ", paused" : "", g_sound_on ? ", sound on" : "");
		if (s.faulted) text += std::format(", FAULTED: {}", s.error);
		if (s.vga.render_mode == vga_render_mode::text)
		{
			json.integer("text_columns", s.vga.text_columns).integer("text_rows", s.vga.text_rows);
			json.integer("cursor_x", s.vga.cursor_x[page]).integer("cursor_y", s.vga.cursor_y[page]);
			const auto screen = read_text_screen();
			json.text("screen", screen);
			if (listed > 0) text += ". The screen:\n" + screen;
		}
		return text;
	}

	bool dui_app::parse_command_line(const std::string_view command_line)
	{
		g_headless = false;
		g_target.clear();
		g_root.clear();
		ui::agent_command_line agent_switches;
		const auto args = command_line_args(command_line);
		for (size_t i = 0; i < args.size(); ++i)
		{
			const auto& arg = args[i];
			if (agent_switches.read(arg)) continue;
			if (core::icmp(arg, "-test") == 0 || core::icmp(arg, "/test") == 0) g_headless = true;
			else if (core::icmp(arg, "-r") == 0 && i + 1 < args.size()) g_root = args[++i];
			else if (g_target.empty()) g_target = arg;
		}

		// -test is an offscreen GUI run, not platform::run's console branch:
		// the shell still has to make the window and exercise its paint path.
		initial_options().offscreen = g_headless;
		// -mcp serves the window to an agent, out of sight unless -mcp-ui:visible
		// asks for it, and -tool: calls one of its tools.
		const auto console = serve_agent(command_line);
		if (agent()) add_agent_tools(*agent());
		return console;
	}

	ui::shell_options dui_app::make_options()
	{
		ui::shell_options options;
		options.client_size = {1280, 800};
		// Any size: a window too small for the picture crops it.
		options.minimum_client = {};
		options.gpu = true;
		options.accepts_drops = true;
		// Realtime: the shell steps a frame at this rate - or, with the sound
		// on, whenever the stream has room for one - and a held key never
		// repeats a menu command.
		options.steps_per_second = frames_per_second;
		// A program's music plays on while the window is minimized.
		options.run_minimized = true;
		// dui keeps no settings: the window opens centred every time.
		options.remember_placement = false;
		return options;
	}

	core::file_path command_line_path(const std::string_view value)
	{
		core::file_path path(value);
		if (!core::is_path(value) && value.find_first_of("\\/") == std::string_view::npos)
		{
			const auto in_current = platform::current_directory().combine_file(value);
			if (!platform::is_directory(path) && platform::exists(in_current)) path = in_current;
		}
		return path;
	}

	bool dui_app::start(std::string_view)
	{
		// A window nobody sees is not heard either: a self-check is over in a
		// moment, and an agent's session out of sight turns the sound on through
		// Machine > Sound if it wants it.
		g_sound_on = !options().offscreen;
		g_client = {};
		g_layout = {};
		g_picture.reset();
		g_keys_down.fill(false);

		g_emulator = std::make_unique<machine>();
		g_host = std::make_unique<folder_host>();
		g_emulator->set_host(g_host.get());

		if (g_headless) platform::attach_console();

		// A program or a folder on the command line (with optional -r <dir> for
		// drive C:), or the current directory so the user can look around from
		// the prompt before starting anything - which is also where one that
		// cannot be opened leaves them, rather than at a blank window that
		// ignores the keyboard.
		if (!g_root.empty())
		{
			const core::folder_path root = platform::canonical_path(core::folder_path(g_root));
			if (g_target.empty()) report(mount(root));
			else report(open_program_in(root, command_line_path(g_target)));
			if (!g_emulator->shell_active()) report(mount(platform::current_directory()));
		}
		else if (g_target.empty())
		{
			report(mount(platform::current_directory()));
		}
		else
		{
			report(open_path(command_line_path(g_target)));
			if (!g_emulator->shell_active()) report(mount(platform::current_directory()));
		}
		return true;
	}

	// One frame of the machine, and its sound to the stream; the title catches
	// up with the program and the mode every 30.
	void dui_app::step(double)
	{
		// EXIT at the prompt is the only thing that ends the session; a
		// program terminating just returns to the shell. Once it has ended,
		// the steps left before the window goes run nothing. In an agent
		// session a guest fault halts the CPU without closing the window so
		// ui_state and dos_debug can inspect it.
		if (!g_emulator || g_emulator->exited()) return;

		pump_agent_queues();
		g_emulator->exec(g_emulator->cycles_per_frame());
		++_step_frames;
		submit_audio();

		if (g_emulator->exited())
		{
			if (!agent() || !g_emulator->faulted()) window().close();
			return;
		}

		if (++_title_steps >= 30)
		{
			_title_steps = 0;
			update_title();
		}
	}

	bool lit_surface(const core::const_surface_ptr& surface)
	{
		if (!surface || surface->empty()) return false;
		const auto* pixels = reinterpret_cast<const uint32_t*>(surface->pixels());
		const auto count = surface->size() / sizeof(uint32_t);
		return std::any_of(pixels, pixels + count, [](const uint32_t p) { return (p & 0xffffff) != 0; });
	}

	// Headless check of everything the window contributes: that a mode has a
	// size, that the scaled picture fits inside the client area, that pixels
	// actually reach the picture that gets drawn, and that a frame updates it
	// in place.
	int dui_app::run_offscreen()
	{
		constexpr int frames = 120;
		int failures = 0;
		int checks = 0;

		auto check = [&](const bool ok, const char* what)
		{
			++checks;
			if (!ok) ++failures;
			platform::write_stdout(std::format("{}: {}\n", ok ? "PASS" : "FAIL", what));
		};

		const int rendered = run_steps(frames);

		check(rendered == frames, "the offscreen run completes every emulated frame");
		check(g_client.cx > 0 && g_client.cy > 0, "the content reported a client area");
		check(g_layout.width > 0 && g_layout.height > 0, "the machine reported a mode size");
		check(g_layout.scale_x >= 1 && g_layout.scale_y >= 1, "the picture scale is a whole number");
		check(g_layout.scale_y <= g_layout.scale_x * 2, "a pixel is no more than twice as tall as wide");
		check(g_layout.x >= 0 && g_layout.y >= 0, "the picture fits inside the content area");
		const core::sizei scaled{g_layout.width * g_layout.scale_x, g_layout.height * g_layout.scale_y};
		check(g_picture && g_picture->dimensions() == scaled, "the picture is the mode at its scale");
		// The prompt has drawn by now, so an all-black picture would mean the
		// framebuffer never reached it.
		check(lit_surface(g_picture), "the framebuffer reached the picture");

		// A repaint has to draw the picture through the render context: a
		// present outside the paint path would be lost on the next repaint.
		screen().dispatch_event({ui::element_event_type::free_graphics_resources, nullptr});
		ui::test::recording_draw_context dc;
		on_window_paint(dc);
		const auto drawn = dc.textures.empty() ? ui::test::recording_draw_context::texture_draw{} : dc.textures.back();
		check(drawn.texture && drawn.texture->surface == g_picture && lit_surface(drawn.texture->surface),
		      "a repaint draws the picture through the render context");
		const auto content = content_bounds();
		check(drawn.bounds == core::recti(core::pointi{content.left + g_layout.x, content.top + g_layout.y}, scaled),
		      "the picture is drawn unscaled where the layout puts it");

		// The next frame goes into the same texture, and only the picture's
		// region is presented again: nothing is painted for it.
		const uint64_t paints = render::ui_perf.paints;
		const uint64_t redraws = render::ui_perf.redraws;
		present();
		platform::pump_events();
		check(drawn.texture && drawn.texture->updates == 2 && render::ui_perf.redraws == redraws + 1 &&
		          render::ui_perf.paints == paints,
		      "a frame updates the picture in place without painting the window");

		// Ctrl+O opens a dialog, which then gets Ctrl's release. Losing the
		// focus lets go of what is held, so the next key types itself rather
		// than arriving as Ctrl+key - which the prompt would drop.
		key_down(platform::key::control, {});
		send_event(ui::focus_changed_event{false, nullptr});
		key_down(platform::key::a, {});
		key_up(platform::key::a, {});
		run_steps(10);
		char screen[4096] = {};
		g_emulator->text_screen(screen, sizeof(screen));
		check(std::string_view(screen).contains(">a"), "a key held when the window loses the focus is let go");
		check(!g_keys_down[size_t(machine_key::a)], "a key's release reaches the machine");

		// A dropped file that is not a DOS program is refused before its folder
		// would be mounted, which brings up a new prompt over what was running.
		platform::test::temp_files temps;
		const auto not_a_program = temps.next_path(".txt");
		platform::open_file(not_a_program, platform::file_open_mode::create);
		const std::string drive = g_host->root();
		const auto refused = open_path(not_a_program);
		g_emulator->text_screen(screen, sizeof(screen));
		check(!refused.empty() && drive == g_host->root() && std::string_view(screen).contains(">a"),
		      "a file that is not a DOS program leaves the machine alone");

		// A program sees a button held until its release arrives, and the
		// middle button is the driver's third.
		const auto buttons = []
		{
			return g_emulator->state().bios.mouse.buttons;
		};
		const core::pointi click{content.left + 1, content.top + 1};
		send_event(ui::pointer_down_event{{.loc = click, .button = platform::pointer_button::right, .keys = {}}});
		send_event(ui::pointer_down_event{{.loc = click, .button = platform::pointer_button::middle, .keys = {}}});
		check(buttons() == 6, "the right and middle buttons reach the machine");
		send_event(ui::pointer_up_event{{.loc = click, .button = platform::pointer_button::right, .keys = {}}});
		send_event(ui::pointer_up_event{{.loc = click, .button = platform::pointer_button::middle, .keys = {}}});
		check(buttons() == 0, "the right and middle buttons are let go");

		// -r mounts one folder as drive C: while running a program stored outside it.
		{
			const auto drive_folder = temps.next_folder("drive");
			platform::create_folder(drive_folder);
			const auto program_path = temps.next_path(".com");
			if (const auto f = platform::open_file(program_path, platform::file_open_mode::create))
			{
				const uint8_t exit0[] = {0xb8, 0x00, 0x4c, 0xcd, 0x21}; // mov ax,4c00h; int 21h
				f->write(exit0, sizeof(exit0));
			}
			const auto err = open_program_in(drive_folder, program_path);
			run_steps(10);
			g_emulator->text_screen(screen, sizeof(screen));
			const auto canonical_drive = platform::canonical_path(drive_folder);
			check(err.empty() && std::string_view(g_host->root()) == canonical_drive.text().sv() &&
			          std::string_view(screen).contains("exit code 0"),
			      "-r mounts a folder as drive C: and runs an external program image");
		}

		// The close box and Alt+F4 end the session through the frame.
		window().close();
		check(!platform::pump_events(), "a close message ends the session");

		platform::write_stdout(std::format("dui: {} checks, {} failed, {} frames (client {}x{}, mode {}x{} at {}x{})\n",
		                                   checks, failures, rendered, g_client.cx, g_client.cy, g_layout.width,
		                                   g_layout.height, g_layout.scale_x, g_layout.scale_y));

		return failures == 0 ? 0 : 1;
	}

	bool dui_app::key(const platform::key key, const platform::key_state keys)
	{
		// Alt/F10 belong to the menu bar and the window's own close handling; feeding
		// them to DOS would turn Alt+F4 into a guest F4 press instead of exiting.
		if (keys.alt || key == platform::key::alt || key == platform::key::left_alt ||
		    key == platform::key::right_alt || key == platform::key::f10)
			return false;
		const auto machine = translate_key(key);
		if (machine == machine_key::none) return false;
		press_key(machine);
		return true;
	}

	bool dui_app::key_up(const platform::key key, const platform::key_state keys)
	{
		const auto machine = translate_key(key);
		if (machine != machine_key::none && g_keys_down[size_t(machine)]) release_key(machine);
		return shell::key_up(key, keys);
	}

	// The shell's loop runs the frames; -test runs the offscreen self-check.
	int dui_app::main_loop()
	{
		return g_headless ? run_offscreen() : shell::main_loop();
	}

	// What the session made goes as the window does: the keys it holds, the
	// sound, and the machine and its drive.
	void dui_app::stop()
	{
		clear_agent_queues();
		stop_audio();
		platform::sound_shutdown();
		g_emulator.reset();
		g_host.reset();
	}

	void dui_app::system_event(const platform::os_event_type event)
	{
		shell::system_event(event);
		if (event == platform::os_event_type::system_suspending)
		{
			stop_audio();
		}
		else if (event == platform::os_event_type::system_resumed && g_sound_on)
		{
			start_audio();
		}
	}
}

int main(int argc, char** argv)
{
	core::set_app_name("dui");
	dui_app app;
	return platform::run(app, argc, argv);
}
