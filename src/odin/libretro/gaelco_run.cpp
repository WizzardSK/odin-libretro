/*
 * Odin libretro core: a Gaelco board run a frame at a time (gaelco_run.hpp).
 * What it does with the controls, the outputs and the settings at power-on
 * is the desktop's: AtvGame and play_atvtrack (host/app/atvtrack_play.cpp),
 * Gaelco3dGame and play_gaelco3d (gaelco3d_play.cpp), RollextGame and
 * play_rollext (rollext_play.cpp), without its window, gamepads and link
 * cable.
 *
 * Copyright (C) 2026 Réda Chérif-Touil
 * Copyright (C) 2026 Daniel Martin
 *
 * Odin is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 */

#include "gaelco_run.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <utility>

#include "odin/host/app/ball_kick.hpp"
#include "odin/host/audio/audio_out.hpp"
#include "odin/host/audio/dac_stage.hpp"
#include "odin/machine/boards/gaelco3d/gaelco3d.hpp"
#include "odin/machine/boards/rollext/rollext.hpp"
#include "odin/machine/cabinet/drive_board.hpp"

namespace odin {

namespace {

/* The operator panel, on the same pins of every board: SERVICE, TEST, the
 * one coin entry, VOLUME + and VOLUME - */
constexpr PortSwitch SERVICE_PIN{ 0, 1 }, TEST_PIN{ 0, 3 }, COIN_PIN{ 0, 5 }, VOLUME_UP_PIN{ 0, 0 }, VOLUME_DOWN_PIN{ 0, 2 };
/* SERVICE of player 1 in CabinetInputs */
constexpr uint16_t SERVICE = 0x4000;
constexpr unsigned COIN_FRAMES = 6;
/* Smashing Drive's volume at power-on, as the desktop sets it: the
 * frames VOLUME + is held for each of its START_VOLUMES (0, 25, 50, 75, 96;
 * host/app/options.hpp, which the core does not take: it needs SDL) */
constexpr unsigned VOLUME_UP_FRAMES[] = { 0, 96, 122, 147, 180 };
constexpr unsigned VOLUME_FROM = 60, VOLUME_DOWN_FRAMES = 200, VOLUME_GAP = 10;
/* Gaelco Football's kick on the right stick, as the desktop's */
constexpr unsigned KICK_FRAMES = 3, KICK_RISE = 3, BACKSWING_FRAMES = 20;
constexpr float KICK_FROM = 0.3f, KICK_REST = 0.2f;
constexpr float KICK_SOFT = 10.0f, KICK_HARD = 127.0f, KICK_GAIN = 1.2f;

std::unique_ptr<AtvTrack>
make_board(const Game &game)
{
	if (game.machine == "smashdrv") {
		const std::span<const uint8_t> program = game.section("program");

		return std::make_unique<Ref010131>(AtvTrack::rom_of(game.section("sdra"), game.section("sdrb"), game.section("sdrc")),
		                                  std::vector<uint8_t>(program.begin(), program.end()));
	}
	std::array<std::vector<uint8_t>, NandBank::CHIPS> nand;

	for (unsigned c = 0; c < NandBank::CHIPS; c++) {
		const std::span<const uint8_t> chip = game.section("nand" + std::to_string(c));

		nand[c].assign(chip.begin(), chip.end());
	}
	return std::make_unique<Ref020419>(std::move(nand), game.section("fpga"));
}

uint8_t
adc_value(const std::array<uint8_t, 2> &span, uint16_t channel)
{
	return static_cast<uint8_t>(std::lround(span[0] + (span[1] - span[0]) * (channel / 65535.0)));
}

/* A board's own picture stretched over the 640 x 480 the renderer draws
 * on, as the desktop's picture_scene (host/app/gaelco_play.cpp) */
PmxScene
picture_scene(const std::vector<uint32_t> &picture, unsigned width, unsigned height)
{
	constexpr uint32_t IMAGE = 1;
	constexpr float LEFT = 0.0f, TOP = 0.0f, RIGHT = 640.0f, BOTTOM = 480.0f;
	constexpr uint8_t COMPARE_ALWAYS = 7, NO_FOG = 2;
	auto image = std::make_shared<PmxImage>();
	PmxScene scene;
	PmxDraw draw{};

	image->id = IMAGE;
	image->width = width;
	image->height = height;
	image->levels.push_back(picture);
	scene.gone_images.push_back(IMAGE);
	scene.new_images.push_back(std::move(image));
	const std::array<std::array<float, 2>, 6> corners{
		{ { LEFT, TOP }, { RIGHT, TOP }, { LEFT, BOTTOM }, { RIGHT, TOP }, { RIGHT, BOTTOM }, { LEFT, BOTTOM } }
	};

	for (const auto &[x, y] : corners)
		scene.vertices.push_back({ x, y, 1.0f, (x - LEFT) / (RIGHT - LEFT), (y - TOP) / (BOTTOM - TOP), 0xFFFFFFFFu, 0 });
	draw.count = static_cast<uint32_t>(scene.vertices.size());
	draw.image = IMAGE;
	draw.compare = COMPARE_ALWAYS;
	draw.fog = NO_FOG;
	draw.wrap_u = draw.wrap_v = PmxWrap::CLAMP;
	draw.smooth = true;
	draw.ignore_texture_alpha = true;
	scene.draws.push_back(draw);
	scene.rendered = true;
	return scene;
}

/* The outputs of a latch of `bits` as JVS counts them, each driven fully */
template <size_t N>
void
latch_outputs(unsigned latch, unsigned bits, std::array<uint8_t, 1> &outputs, std::array<uint8_t, N> &levels)
{
	outputs.fill(0);
	levels.fill(0);
	for (unsigned bit = 0; bit < bits; bit++)
		if (latch & 1u << bit) {
			outputs[0] = static_cast<uint8_t>(outputs[0] | 0x80u >> bit);
			levels[bit] = 255;
		}
}

/* ─── ATV Track, Smashing Drive, Gaelco Football (PowerVR) ─── */

class AtvRun final : public GaelcoRun {
public:
	AtvRun(const Game &game, const std::string &kept, std::optional<unsigned> volume_frames);

	void run_frame(const CabinetInputs &in, const GaelcoLook &look) override;
	GaelcoScene take_scene() override
	{
		GaelcoScene scene;

		scene.pmx = m_board->take_scene();
		if (scene.pmx.rendered)
			scene.kind = GaelcoScene::Kind::PMX;
		return scene;
	}
	bool blanked() const override { return m_board->dac_blanked(); }
	unsigned frame() const override { return m_board->frame(); }
	/* Its own timing gives 60.08 (hikaru.cpp); a frame of the board's
	 * DAC holds 1/59.39 s (frame_nanoseconds) */
	double fps() const override { return 59.3916; }
	double sound_rate() const override { return static_cast<double>(AtvTrack::DAC_RATE); }
	const std::vector<int16_t> &sound() const override { return m_board->sound(); }
	const std::vector<int16_t> &woofer() const override { return m_board->woofer(); }
	unsigned widens() const override { return m_widens; }
	std::span<const uint8_t> io_outputs() const override { return m_outputs; }
	std::span<const uint8_t> output_levels() const override { return m_levels; }
	std::optional<int> drive_torque() const override;
	bool save_state(const std::string &path) override { return m_board->save_state(path); }
	bool load_state(const std::string &path) override { return m_board->load_state(path); }
	void power_off() override;

private:
	struct Kick {
		float x = 0.0f, forward = 0.0f, back = 0.0f;
		unsigned rise = 0, frames = 0, rested = 0;
		bool spent = false;
		AtvTrack::BallSensors::value_type sensors = AtvTrack::BALL_AT_REST;
	};

	void read_controls(const CabinetInputs &in);
	void read_kick(const CabinetInputs &in, unsigned player);

	std::string m_kept;
	std::unique_ptr<AtvTrack> m_board;
	std::vector<GameControl> m_wiring;
	std::vector<PortSwitch> m_grounded;
	std::vector<unsigned> m_grounded_analog;
	std::array<std::optional<std::array<uint8_t, 2>>, 2> m_balls;
	unsigned m_volume_down, m_volume_up;
	unsigned m_coin = 0;
	Kick m_kick[2];
	std::array<uint8_t, 3> m_outputs{};
	std::array<uint8_t, 24> m_levels{};
	bool m_wheel_motor;
	unsigned m_widens;
};

AtvRun::AtvRun(const Game &game, const std::string &kept, std::optional<unsigned> volume_frames)
	: m_kept(kept), m_board(make_board(game)), m_wiring(game.controls), m_grounded(game.grounded_pins),
	  m_grounded_analog(game.grounded_analog), m_volume_down(volume_frames ? VOLUME_DOWN_FRAMES : 0),
	  m_volume_up(volume_frames.value_or(0)), m_wheel_motor(game.wheel_motor),
	  m_widens(game.widescreen ? Pmx1::WIDTH : 0)
{
	for (const GameControl &control : m_wiring)
		if (control.ball != GameControl::Ball::NONE) {
			std::optional<std::array<uint8_t, 2>> &stick = m_balls[control.player & 1];

			if (!stick)
				stick.emplace();
			(*stick)[control.ball == GameControl::Ball::FORWARD] = control.analog;
		}
	m_board->set_name(game.name);
	m_board->set_verbose(false);
	m_board->set_motion_platform(game.motion_platform);
	if (!m_kept.empty())
		m_board->load_kept(m_kept);
	m_board->reset();

	/* No link cable: a game that keeps a Link Mode plays alone (NO LINK),
	 * as the desktop sets it without the cable */
	if (game.link.seat_in == Game::Link::In::FLASH)
		m_board->set_flash_setting(game.link.seat_byte, game.link.seat_shift, game.link.seat_bits, 0);
	else if (game.link.seat_in == Game::Link::In::NAND)
		m_board->set_nand_setting(game.link.seat_byte, game.link.seat_shift, game.link.seat_bits, 0);
	/* The standard cabinet: a setting another cabinet asks for back to the
	 * standard one's, only from that cabinet's own */
	for (const Game::Cabinet &model : game.cabinets) {
		if (!model.nand_setting)
			continue;

		const Game::Cabinet::Setting &setting = *model.nand_setting;
		const bool played = game.cabinet == model.id;

		m_board->set_nand_setting(setting.byte, 0, 8, played ? setting.value : setting.standard,
		                          played ? std::nullopt : std::optional<uint8_t>(setting.value));
	}
}

void
AtvRun::power_off()
{
	if (!m_kept.empty())
		m_board->save_kept(m_kept);
}

std::optional<int>
AtvRun::drive_torque() const
{
	if (!m_wheel_motor)
		return std::nullopt;

	const auto &motors = m_board->motors();

	return (static_cast<int>(motors[0]) - static_cast<int>(motors[1])) * DriveBoard::MOST / 255;
}

void
AtvRun::read_kick(const CabinetInputs &in, unsigned player)
{
	Kick &kick = m_kick[player];
	const auto axis = [&](unsigned half) {
		return (static_cast<float>(in.jvs_analog[(*m_balls[player])[half] & 7]) - 32768.0f) / 32768.0f;
	};
	const float x = axis(0), forward = -axis(1), far = std::hypot(x, forward);

	kick.back = std::max(kick.back, -forward);
	kick.rested = far < KICK_REST ? kick.rested + 1 : 0;
	if (kick.rested >= BACKSWING_FRAMES)
		kick.back = 0.0f;

	if (kick.frames > 0) {
		if (--kick.frames == 0)
			kick.sensors = AtvTrack::BALL_AT_REST;
	} else if (kick.spent) {
		kick.spent = forward > KICK_REST;
	} else if (forward > KICK_FROM) {
		if (forward >= kick.forward) {
			kick.forward = forward;
			kick.x = x;
		}
		if (++kick.rise >= KICK_RISE) {
			const float travel = std::clamp((std::hypot(kick.x, kick.forward) - KICK_FROM) / (1.0f - KICK_FROM), 0.0f, 1.0f);
			const float power = KICK_SOFT + (KICK_HARD - KICK_SOFT) * travel * travel * travel;
			const float force = power / KICK_GAIN / std::sqrt(2.0f * (1.0f + kick.x * kick.x));
			const auto side = [&](float turned) { return static_cast<uint8_t>(128.0f + force * (1.0f + turned)); };

			kick.sensors = { static_cast<uint8_t>(0x30 + static_cast<int>(kick.back * 200.0f)), side(-kick.x), side(kick.x) };
			kick.frames = KICK_FRAMES;
			kick.spent = true;
			kick.back = kick.forward = 0.0f;
			kick.rise = 0;
		}
	} else {
		kick.forward = 0.0f;
		kick.rise = 0;
	}
}

void
AtvRun::read_controls(const CabinetInputs &in)
{
	std::array<uint8_t, 4> switches{};
	std::array<uint8_t, 4> analog{ 0x80, 0x80, 0x80, 0x80 };
	const auto close = [&](PortSwitch pin) {
		switches[pin.group] = static_cast<uint8_t>(switches[pin.group] | 1u << pin.bit);
	};

	if (in.jvs_coin[0] || in.jvs_coin[1])
		m_coin = COIN_FRAMES;
	if (m_coin > 0) {
		close(COIN_PIN);
		m_coin--;
	}
	if (in.jvs_system & 0x80)
		close(TEST_PIN);
	if (in.jvs_player[0] & SERVICE)
		close(SERVICE_PIN);

	const unsigned up_from = VOLUME_FROM + m_volume_down + VOLUME_GAP;

	if (frame() >= VOLUME_FROM && frame() < VOLUME_FROM + m_volume_down)
		close(VOLUME_DOWN_PIN);
	else if (m_volume_down && frame() >= up_from && frame() < up_from + m_volume_up)
		close(VOLUME_UP_PIN);
	for (const GameControl &control : m_wiring) {
		if (control.port && in.jvs_player[control.button.player & 1] & control.button.mask)
			close(*control.port);
		if (control.span)
			analog[control.analog & 3] = adc_value(*control.span, in.jvs_analog[control.analog & 7]);
	}
	for (const PortSwitch pin : m_grounded)
		close(pin);
	for (const unsigned channel : m_grounded_analog)
		analog[channel & 3] = 0;
	if (m_balls[0] || m_balls[1]) {
		for (unsigned player = 0; player < 2; player++)
			if (m_balls[player])
				read_kick(in, player);
		m_board->set_ball_sensors({ m_kick[0].sensors, m_kick[1].sensors },
		                          { m_kick[0].frames > 0, m_kick[1].frames > 0 });
	}
	m_board->set_switches(switches);
	m_board->set_analog(analog);
}

void
AtvRun::run_frame(const CabinetInputs &in, const GaelcoLook &look)
{
	read_controls(in);
	m_board->set_look(look.scale, look.flat_mode, look.card_sorts);
	m_board->set_wide(look.wide * Pmx1::WIDTH / 640);
	m_board->run_frame();
	m_outputs.fill(0);
	m_levels.fill(0);
	for (unsigned bit = 0; bit < 11; bit++)
		if (m_board->system_pins() & 1u << bit) {
			m_outputs[bit / 8] = static_cast<uint8_t>(m_outputs[bit / 8] | 0x80u >> (bit % 8));
			m_levels[bit] = 255;
		}
	for (unsigned channel = 0; channel < 4; channel++) {
		m_levels[16 + channel] = m_board->motors()[channel];
		if (m_levels[16 + channel])
			m_outputs[2] = static_cast<uint8_t>(m_outputs[2] | 0x80u >> channel);
	}
}

/* ─── Speed Up, Surf Planet, Radikal Bikers, Football Power (Gaelco 3D) ─── */

constexpr PortSwitch G3D_COIN_PIN{ 2, 0 }, G3D_SERVICE_PIN{ 2, 2 }, G3D_TEST_PIN{ 2, 3 };
/* Speed Up's SERVICE and TEST are on 0x51003C */
constexpr PortSwitch SPEEDUP_SERVICE_PIN{ 3, 8 }, SPEEDUP_TEST_PIN{ 3, 9 };
constexpr float BALL_LIFT = 120.0f;	/* HEURISTIC, as the desktop's */
constexpr float BALL_SOFT = 21.0f;
/* Speed Up's wheel motor at its full voltage (gaelco3d_play.cpp) */
constexpr int MOTOR_FULL = 74;
/* Speed Up's seat woofer cut off as the desktop's default (120 Hz,
 * [sound.speedup] woofer_cutoff) */
constexpr double SEAT_WOOFER_HZ = 120.0;

/* The texture ROMs' slots of 4 MB: 8 when the game fills one of the upper
 * four, else 4 */
unsigned
texture_slots(const Game &game)
{
	for (unsigned slot = 4; slot < 8; slot++)
		if (!game.section("texture" + std::to_string(slot)).empty())
			return 8;
	return 4;
}

Gaelco3d::Roms
gaelco3d_roms(const Game &game)
{
	Gaelco3d::Roms roms;
	const auto take = [&game](const char *section) {
		const std::span<const uint8_t> bytes = game.section(section);

		return std::vector<uint8_t>(bytes.begin(), bytes.end());
	};
	const unsigned lanes = game.section("program2").empty() ? 2 : 4;
	const unsigned slots = texture_slots(game);

	roms.program.assign(0x200000, 0);
	for (unsigned lane = 0; lane < lanes; lane++) {
		const std::span<const uint8_t> bytes = game.section("program" + std::to_string(lane));

		for (size_t i = 0; i < bytes.size() && i * lanes + lane < roms.program.size(); i++)
			roms.program[i * lanes + lane] = bytes[i];
	}
	roms.tms = take("tms");
	roms.adsp = take("adsp");
	roms.texture.assign(slots * 0x400000, 0);
	for (unsigned slot = 0; slot < slots; slot++) {
		const std::span<const uint8_t> bytes = game.section("texture" + std::to_string(slot));

		std::copy_n(bytes.begin(), std::min<size_t>(bytes.size(), 0x400000), roms.texture.begin() + slot * 0x400000);
	}
	roms.texmask = take("texmask");
	roms.texmask.resize(std::max<size_t>(roms.texmask.size(), 0x80000), 0);
	roms.boot = take("boot");
	roms.pic = take("pic");
	roms.kick_sensors = game.machine == "footbpow";
	roms.m68000 = game.machine == "speedup" || game.machine == "surfplnt";
	roms.speed_up = game.machine == "speedup";
	roms.surf_planet = game.machine == "surfplnt";
	return roms;
}

class Gaelco3dBoardRun final : public GaelcoRun {
public:
	Gaelco3dBoardRun(const Game &game, const std::string &kept);

	void run_frame(const CabinetInputs &in, const GaelcoLook &look) override;
	GaelcoScene take_scene() override { return std::exchange(m_scene, GaelcoScene{}); }
	unsigned frame() const override { return m_board->frame(); }
	double fps() const override { return 1e9 / static_cast<double>(m_board->frame_nanoseconds()); }
	double sound_rate() const override { return static_cast<double>(Gaelco3d::SOUND_RATE); }
	const std::vector<int16_t> &sound() const override { return m_board->sound(); }
	/* Speed Up: its seat speakers with its woofer's lows (seat_sound);
	 * the others: the woofer channel and the fourth */
	const std::vector<int16_t> &woofer() const override { return m_speedup ? m_seat : m_board->option_sound(); }
	bool seat_sound() const override { return m_speedup; }
	void set_woofer_cutoff(double hz) override { m_woofer_hz = hz; }
	unsigned widens() const override { return m_widens; }
	std::span<const uint8_t> io_outputs() const override { return m_outputs; }
	std::span<const uint8_t> output_levels() const override { return m_levels; }
	std::optional<int> drive_torque() const override
	{
		if (!m_wheel_motor)
			return std::nullopt;
		const int most = DriveBoard::MOST;

		return std::clamp(-m_board->motor() * most / MOTOR_FULL, -most, most);
	}
	bool save_state(const std::string &path) override { return m_board->save_state(path); }
	bool load_state(const std::string &path) override { return m_board->load_state(path); }
	void power_off() override
	{
		if (!m_kept.empty())
			m_board->save_kept(m_kept);
	}

private:
	void read_controls(const CabinetInputs &in);

	std::string m_kept;
	std::unique_ptr<Gaelco3d> m_board;
	std::vector<GameControl> m_wiring;
	std::vector<PortSwitch> m_grounded;
	bool m_speedup, m_wheel_motor;
	BallSticks m_balls;
	BallKick m_kick[2]{ { Gaelco3d::BALL_AT_REST, BALL_LIFT, BALL_SOFT }, { Gaelco3d::BALL_AT_REST, BALL_LIFT, BALL_SOFT } };
	unsigned m_coin = 0;
	std::array<uint8_t, 1> m_outputs{};
	std::array<uint8_t, 8> m_levels{};
	LowPass m_woofer_low{ SEAT_WOOFER_HZ, static_cast<int>(Gaelco3d::SOUND_RATE) };
	std::atomic<double> m_woofer_hz{ SEAT_WOOFER_HZ };
	double m_low_hz = SEAT_WOOFER_HZ;
	std::vector<int16_t> m_seat;
	/* The texture ROMs in rows of 4096 texels, as the GPU takes them */
	unsigned m_texture_rows;
	unsigned m_widens;
	GaelcoScene m_scene;
};

Gaelco3dBoardRun::Gaelco3dBoardRun(const Game &game, const std::string &kept)
	: m_kept(kept), m_board(std::make_unique<Gaelco3d>(gaelco3d_roms(game))), m_wiring(game.controls),
	  m_grounded(game.grounded_pins), m_speedup(game.machine == "speedup"), m_wheel_motor(game.wheel_motor),
	  m_balls(ball_sticks(game.controls)), m_texture_rows(texture_slots(game) * (0x400000 / 4096)),
	  m_widens(game.widescreen ? Gaelco3dVideo::WIDTH : 0)
{
	m_board->set_name(game.name);
	m_board->set_verbose(false);
	if (!m_kept.empty())
		m_board->load_kept(m_kept);
	m_board->reset();
	/* No link cable: a game that keeps its cabinet number plays alone, as
	 * the desktop sets it without the cable */
	if (game.link.seat_in == Game::Link::In::EEPROM)
		m_board->set_eeprom_setting(game.link.seat_byte, game.link.seat_shift, game.link.seat_bits, 0);
}

void
Gaelco3dBoardRun::read_controls(const CabinetInputs &in)
{
	std::array<uint16_t, 4> switches{};
	std::array<uint8_t, 4> analog{ 0x80, 0x80, 0x80, 0x80 };
	const auto close = [&](PortSwitch pin) {
		switches[pin.group] = static_cast<uint16_t>(switches[pin.group] | 1u << pin.bit);
	};

	if (in.jvs_coin[0] || in.jvs_coin[1])
		m_coin = COIN_FRAMES;
	if (m_coin > 0) {
		close(G3D_COIN_PIN);
		m_coin--;
	}
	if (in.jvs_system & 0x80)
		close(m_speedup ? SPEEDUP_TEST_PIN : G3D_TEST_PIN);
	if (in.jvs_player[0] & SERVICE)
		close(m_speedup ? SPEEDUP_SERVICE_PIN : G3D_SERVICE_PIN);
	for (const GameControl &control : m_wiring) {
		if (control.port && in.jvs_player[control.button.player & 1] & control.button.mask)
			close(*control.port);
		for (const GameControl::Position &position : control.positions)
			for (const JvsSwitch &sw : position.switches)
				if (control.port && in.jvs_player[sw.player & 1] & sw.mask)
					close(*control.port);
		if (control.span)
			analog[control.analog & 3] = adc_value(*control.span, in.jvs_analog[control.analog & 7]);
	}
	for (const PortSwitch pin : m_grounded)
		close(pin);
	for (unsigned player = 0; player < 2; player++)
		if (m_balls[player])
			m_kick[player].read(in, *m_balls[player]);
	/* The PIC sends the peaks of the side sensors and twice the mean of
	 * the middle one (gaelco3d_play.cpp) */
	const auto levels = [](const BallKick::Sensors &sensors) {
		return std::array<uint8_t, 3>{ static_cast<uint8_t>(0x80 + (sensors[0] - 0x80) / 2), sensors[1], sensors[2] };
	};

	m_board->set_ball_sensors({ levels(m_kick[0].sensors()), levels(m_kick[1].sensors()) });
	m_board->set_switches(switches);
	m_board->set_analog(analog);
}

void
Gaelco3dBoardRun::run_frame(const CabinetInputs &in, const GaelcoLook &look)
{
	read_controls(in);
	/* Above the board's resolution, or wide, the GPU draws each field; a
	 * card whose textures cannot hold the texture ROMs gets the board's
	 * own picture */
	const bool fits = m_texture_rows <= look.largest_texture;
	const unsigned wide = fits ? look.wide : 0;
	const bool fine = (look.scale > 1 || wide) && fits;

	m_board->set_one_picture(!look.board_fields);
	m_board->set_gpu(fine, look.native, look.wide_edges);
	m_board->set_wide(wide);
	m_board->run_frame();
	if (m_speedup) {
		if (const double hz = m_woofer_hz; hz != m_low_hz) {
			m_woofer_low = LowPass(hz, static_cast<int>(Gaelco3d::SOUND_RATE));
			m_low_hz = hz;
		}
		const std::vector<int16_t> &seat = m_board->option_sound(), &woofer = m_board->woofer_sound();

		m_seat.clear();
		for (size_t i = 0; i < woofer.size() && 2 * i + 1 < seat.size(); i++) {
			const int low = m_woofer_low(woofer[i]);

			for (unsigned side = 0; side < 2; side++)
				m_seat.push_back(static_cast<int16_t>(std::clamp(seat[2 * i + side] + low, -32768, 32767)));
		}
	}
	latch_outputs(m_board->outputs(), 8, m_outputs, m_levels);

	GaelcoScene scene;

	if (fine) {
		scene.kind = GaelcoScene::Kind::GAELCO3D;
		scene.gaelco3d = m_board->take_scene();
		/* The palette of a scene not drawn goes with the next */
		if (m_scene.kind == GaelcoScene::Kind::GAELCO3D && scene.gaelco3d.palette.empty())
			scene.gaelco3d.palette = std::move(m_scene.gaelco3d.palette);
	} else {
		scene.kind = GaelcoScene::Kind::PMX;
		scene.pmx = picture_scene(m_board->picture(), Gaelco3d::WIDTH, Gaelco3d::HEIGHT);
	}
	m_scene = std::move(scene);
}

/* ─── Rolling Extreme (TMS320C82) ─── */

constexpr double ROLLEXT_DAC_RATE = static_cast<double>(Rollext::SOUND_CLOCK_HZ) / Rollext::SOUND_DIVIDER;
/* The four channels' analog stages on the board and the coupling into the
 * amplifiers (rollext_play.cpp) */
constexpr DacStage::Parts FRONT{ 3300, 1e-9, 56e3, 330e-12, 56e3, 680e-12, 56e3, 100e-12 };
constexpr DacStage::Parts LOWS{ 4700, 1e-9, 56e3, 8.2e-9, 56e3, 15e-9, 56e3, 2.2e-9 };
constexpr double COUPLING = 220e-9 * (2200.0 * 2200.0 / (2200.0 + 2200.0) + 60e3);
constexpr PortSwitch ROLLEXT_COIN_PIN{ 3, 0 }, ROLLEXT_SERVICE_PIN{ 0, 1 }, ROLLEXT_TEST_PIN{ 0, 3 };

Rollext::Roms
rollext_roms(const Game &game)
{
	const auto take = [&game](const std::string &section) {
		const std::span<const uint8_t> bytes = game.section(section);

		return std::vector<uint8_t>(bytes.begin(), bytes.end());
	};
	Rollext::Roms roms;

	roms.rom0 = take("rom0");
	roms.flash = take("flash");
	for (unsigned n = 0; n < roms.texture.size(); n++)
		roms.texture[n] = take("texture" + std::to_string(n));
	return roms;
}

class RollextRun final : public GaelcoRun {
public:
	RollextRun(const Game &game, const std::string &kept);

	void run_frame(const CabinetInputs &in, const GaelcoLook &look) override;
	GaelcoScene take_scene() override { return std::exchange(m_scene, GaelcoScene{}); }
	unsigned frame() const override { return m_board->frame(); }
	double fps() const override { return 1e9 / static_cast<double>(Rollext::FRAME_NANOSECONDS); }
	double sound_rate() const override { return ROLLEXT_DAC_RATE; }
	const std::vector<int16_t> &sound() const override { return m_front; }
	const std::vector<int16_t> &woofer() const override { return m_lows; }
	unsigned widens() const override { return m_widens; }
	std::span<const uint8_t> io_outputs() const override { return m_outputs; }
	std::span<const uint8_t> output_levels() const override { return m_levels; }
	std::optional<int> drive_torque() const override
	{
		if (!m_wheel_motor)
			return std::nullopt;
		const int most = DriveBoard::MOST;

		return std::clamp(-m_board->motor() * most / 127, -most, most);
	}
	bool save_state(const std::string &path) override { return m_board->save_state(path); }
	bool load_state(const std::string &path) override { return m_board->load_state(path); }
	void power_off() override
	{
		if (!m_kept.empty())
			m_board->save_kept(m_kept);
	}

private:
	void read_controls(const CabinetInputs &in);

	std::string m_kept;
	std::unique_ptr<Rollext> m_board;
	std::vector<GameControl> m_wiring;
	std::vector<PortSwitch> m_grounded;
	bool m_wheel_motor;
	unsigned m_coin = 0;
	std::array<uint8_t, 1> m_outputs{};
	std::array<uint8_t, 4> m_levels{};
	std::array<DacStage, 4> m_stages{ DacStage(FRONT, ROLLEXT_DAC_RATE, FRONT.r_iv, COUPLING),
		                          DacStage(FRONT, ROLLEXT_DAC_RATE, FRONT.r_iv, COUPLING),
		                          DacStage(LOWS, ROLLEXT_DAC_RATE, FRONT.r_iv, COUPLING),
		                          DacStage(LOWS, ROLLEXT_DAC_RATE, FRONT.r_iv, COUPLING) };
	std::vector<int16_t> m_front, m_lows;
	unsigned m_widens;
	GaelcoScene m_scene;
};

RollextRun::RollextRun(const Game &game, const std::string &kept)
	: m_kept(kept), m_board(std::make_unique<Rollext>(rollext_roms(game))), m_wiring(game.controls),
	  m_grounded(game.grounded_pins), m_wheel_motor(game.wheel_motor), m_widens(game.widescreen ? Rollext::WIDTH : 0)
{
	m_board->set_name(game.name);
	m_board->set_verbose(false);
	if (!m_kept.empty())
		m_board->load_kept(m_kept);
	m_board->reset();
	/* The cabinet played, as its operator sets it in the test menu; another
	 * one, the standard cabinet's value back, only from its own */
	for (const Game::Cabinet &model : game.cabinets) {
		if (!model.eeprom_setting)
			continue;

		const Game::Cabinet::Setting &setting = *model.eeprom_setting;
		const bool played = game.cabinet == model.id;

		m_board->set_eeprom_setting(setting.byte, played ? setting.value : setting.standard,
		                            played ? std::nullopt : std::optional<uint8_t>(setting.value));
	}
}

void
RollextRun::read_controls(const CabinetInputs &in)
{
	std::array<uint16_t, 4> switches{};
	std::array<uint8_t, Rollext::ADCS> analog{ 0x80, 0x80 };
	const auto close = [&](PortSwitch pin) {
		switches[pin.group] = static_cast<uint16_t>(switches[pin.group] | 1u << pin.bit);
	};

	if (in.jvs_coin[0] || in.jvs_coin[1])
		m_coin = COIN_FRAMES;
	if (m_coin > 0) {
		close(ROLLEXT_COIN_PIN);
		m_coin--;
	}
	if (in.jvs_system & 0x80)
		close(ROLLEXT_TEST_PIN);
	if (in.jvs_player[0] & SERVICE)
		close(ROLLEXT_SERVICE_PIN);
	for (const GameControl &control : m_wiring) {
		if (control.port && in.jvs_player[control.button.player & 1] & control.button.mask)
			close(*control.port);
		if (control.span && size_t{ control.analog } < analog.size())
			analog[control.analog] = adc_value(*control.span, in.jvs_analog[control.analog & 7]);
	}
	for (const PortSwitch pin : m_grounded)
		close(pin);
	m_board->set_switches(switches);
	m_board->set_analog(analog);
}

void
RollextRun::run_frame(const CabinetInputs &in, const GaelcoLook &look)
{
	read_controls(in);
	const bool fits = D3plusScene::SHEET_W <= look.largest_texture && D3plusScene::SHEET_H <= look.largest_texture;
	const unsigned wide = fits ? look.wide : 0;
	const bool fine = (look.scale > 1 || wide) && fits;

	m_board->d3plus().set_gpu(fine, look.native);
	m_board->set_wide(wide * Rollext::WIDTH / 640);
	m_board->run_frame();

	const auto through = [](const std::vector<int16_t> &from, DacStage &even, DacStage &odd, std::vector<int16_t> &out) {
		out.resize(from.size());
		for (size_t i = 0; i + 1 < from.size(); i += 2) {
			out[i] = even(from[i]);
			out[i + 1] = odd(from[i + 1]);
		}
	};

	through(m_board->sound(), m_stages[0], m_stages[1], m_front);
	through(m_board->option_sound(), m_stages[2], m_stages[3], m_lows);
	latch_outputs(m_board->outputs(), 4, m_outputs, m_levels);

	GaelcoScene scene;

	if (fine) {
		scene.kind = GaelcoScene::Kind::D3PLUS;
		scene.d3plus = m_board->d3plus().scene();
	} else {
		scene.kind = GaelcoScene::Kind::PMX;
		scene.pmx = picture_scene(m_board->picture(), Rollext::WIDTH, Rollext::HEIGHT);
	}
	m_scene = std::move(scene);
}

} /* namespace */

unsigned
GaelcoRun::volume_up_frames(unsigned start_volume)
{
	return VOLUME_UP_FRAMES[std::min<size_t>(start_volume, std::size(VOLUME_UP_FRAMES) - 1)];
}

bool
GaelcoRun::runs(const std::string &machine)
{
	return machine == "atvtrack" || machine == "smashdrv" || gaelco3d_machine(machine) || rollext_machine(machine);
}

std::unique_ptr<GaelcoRun>
GaelcoRun::make(const Game &game, const std::string &kept, std::optional<unsigned> volume_frames)
{
	if (gaelco3d_machine(game.machine))
		return std::make_unique<Gaelco3dBoardRun>(game, kept);
	if (rollext_machine(game.machine))
		return std::make_unique<RollextRun>(game, kept);
	return std::make_unique<AtvRun>(game, kept, volume_frames);
}

} /* namespace odin */
